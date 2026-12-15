// Wi-Fy Launcher friends server.
// Needs Node.js 18 or newer. No packages to install.
// Start:  node server.js            (port 3000, or set PORT=8080 before starting)
// Data is kept in data.json next to this file.

const http = require('http');
const fs = require('fs');
const crypto = require('crypto');

const PORT = Number(process.env.PORT) || 3000;
const DB_FILE = process.env.DB_FILE || __dirname + '/data.json';
const ONLINE_MS = 90 * 1000;          // a player is "online" if they sent a heartbeat in the last 90 s
const NICK = /^[A-Za-z0-9_]{3,16}$/;

// users live in an object without a prototype, so nicks like "constructor" or "__proto__" are ordinary keys
let db = { users: Object.create(null), globalChat: [], directChat: Object.create(null), notifications: Object.create(null) };
try {
  const loaded = JSON.parse(fs.readFileSync(DB_FILE, 'utf8'));
  db.users = Object.assign(Object.create(null), loaded.users || {});
  db.globalChat = Array.isArray(loaded.globalChat) ? loaded.globalChat : [];
  db.directChat = Object.assign(Object.create(null), loaded.directChat || {});
  db.notifications = Object.assign(Object.create(null), loaded.notifications || {});
} catch (e) { /* first start */ }

let saveTimer = null;
function save() {                      // write at most once per second
  if (saveTimer) return;
  saveTimer = setTimeout(() => {
    saveTimer = null;
    fs.writeFile(DB_FILE, JSON.stringify(db), () => {});
  }, 1000);
}
function hashPass(pass, salt) {
  return crypto.createHash('sha256').update(salt + pass).digest('hex');
}
function send(res, code, obj) {
  res.writeHead(code, { 'Content-Type': 'application/json; charset=utf-8' });
  res.end(JSON.stringify(obj));
}
// Reads a JSON body. A body over 300 000 characters is read to the end but not stored,
// and the caller answers 413 (destroying the socket made the client get no answer at all).
function readBody(req) {
  return new Promise((resolve) => {
    let data = '';
    let tooLarge = false;
    req.on('data', (c) => {
      if (tooLarge) return;
      data += c;
      if (data.length > 300000) { tooLarge = true; data = ''; }
    });
    req.on('end', () => {
      if (tooLarge) return resolve({ __tooLarge: true });
      try { resolve(JSON.parse(data || '{}')); } catch (e) { resolve({}); }
    });
    req.on('error', () => resolve({}));
  });
}
function nickByToken(token) {
  if (!token) return null;
  for (const nick of Object.keys(db.users)) if (db.users[nick].token === token) return nick;
  return null;
}
// every user record has the same lists, so older entries are upgraded on the fly
function ensureLists(u) {
  u.friends = u.friends || []; u.incoming = u.incoming || []; u.outgoing = u.outgoing || [];
  return u;
}
const without = (list, nick) => list.filter((n) => n !== nick);
const rate = new Map();
function rateAllowed(nick) {
  const now = Date.now(), old = rate.get(nick) || [];
  const recent = old.filter((t) => now - t < 10000);
  if (recent.length >= 8) return false;
  recent.push(now); rate.set(nick, recent); return true;
}
function pushNotice(nick, type, text, from) {
  const list = db.notifications[nick] || (db.notifications[nick] = []);
  list.push({ id: crypto.randomBytes(8).toString('hex'), type, text: String(text).slice(0, 180), from: from || '', ts: Date.now(), read: false });
  if (list.length > 100) list.splice(0, list.length - 100);
}
function cleanMessage(text) {
  return typeof text === 'string' ? text.trim().replace(/[\u0000-\u0008\u000B\u000C\u000E-\u001F]/g, '').slice(0, 1000) : '';
}
function areFriends(a, b) {
  return !!db.users[a] && !!db.users[b] && ensureLists(db.users[a]).friends.includes(b) && ensureLists(db.users[b]).friends.includes(a);
}

// ---- support: a message from the launcher goes to the team's Telegram chat.
// Set on the server:  TG_TOKEN=<bot token>  TG_CHAT_ID=<your chat id>   (never put the token in code)
// Optional: TG_API=<base url>, used by tests.
const TG_TOKEN = process.env.TG_TOKEN || '';
const TG_CHAT_ID = process.env.TG_CHAT_ID || '';
const TG_API = process.env.TG_API || 'https://api.telegram.org';
const supportHits = new Map();          // ip -> timestamps of recent messages
function supportAllowed(ip) {           // at most 5 messages per minute from one address
  const now = Date.now();
  const arr = (supportHits.get(ip) || []).filter((t) => now - t < 60000);
  if (arr.length >= 5) { supportHits.set(ip, arr); return false; }
  arr.push(now); supportHits.set(ip, arr);
  return true;
}
function sendTelegram(text) {
  return new Promise((resolve) => {
    if (!TG_TOKEN || !TG_CHAT_ID) return resolve(false);
    const payload = JSON.stringify({ chat_id: TG_CHAT_ID, text: text.slice(0, 4000) });
    let u;
    try { u = new URL('/bot' + TG_TOKEN + '/sendMessage', TG_API); } catch (e) { return resolve(false); }
    const lib = u.protocol === 'https:' ? require('https') : require('http');
    const rq = lib.request(u, { method: 'POST', headers: { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(payload) } }, (rs) => {
      rs.resume(); resolve(rs.statusCode === 200);
    });
    rq.on('error', () => resolve(false));
    rq.setTimeout(10000, () => { rq.destroy(); resolve(false); });
    rq.end(payload);
  });
}

http.createServer(async (req, res) => {
  const url = new URL(req.url, 'http://localhost');
  const body = req.method === 'POST' ? await readBody(req) : {};
  if (body.__tooLarge) return send(res, 413, { error: 'Слишком большой запрос' });
  const me = nickByToken(req.headers['x-token']);
  try {
    // health check for hosting (Render, etc.): answers 200 without a token
    if (req.method === 'GET' && url.pathname === '/health') return send(res, 200, { ok: true, version: 'support-2', support: true });

    if (req.method === 'POST' && url.pathname === '/register') {
      if (!NICK.test(body.nick || '')) return send(res, 400, { error: 'Ник: 3–16 символов, латиница, цифры или _' });
      if (typeof body.password !== 'string' || body.password.length < 4) return send(res, 400, { error: 'Пароль: минимум 4 символа' });
      if (db.users[body.nick]) return send(res, 409, { error: 'Такой ник уже занят' });
      const salt = crypto.randomBytes(8).toString('hex');
      const token = crypto.randomBytes(24).toString('hex');
      db.users[body.nick] = ensureLists({ salt, pass: hashPass(body.password, salt), token, joinAddr: '', lastSeen: 0 });
      db.notifications[body.nick] = [];
      save();
      return send(res, 200, { token });
    }

    if (req.method === 'POST' && url.pathname === '/login') {
      const u = db.users[body.nick];
      if (!u || u.pass !== hashPass(String(body.password || ''), u.salt)) return send(res, 401, { error: 'Неверный ник или пароль' });
      u.token = crypto.randomBytes(24).toString('hex');   // a new session each login
      save();
      return send(res, 200, { token: u.token });
    }

    if (req.method === 'GET' && url.pathname.startsWith('/skin/')) {
      const skinNick = decodeURIComponent(url.pathname.slice(6));
      const su = NICK.test(skinNick) ? db.users[skinNick] : null;
      if (!su || !su.skin) return send(res, 404, { error: 'Нет скина' });
      res.writeHead(200, { 'Content-Type': 'image/png', 'Cache-Control': 'public, max-age=300' });
      return res.end(Buffer.from(su.skin, 'base64'));
    }

    // support: forwarded to Telegram; answered before the sign-in check, so the launcher does not need an account
    if (req.method === 'POST' && url.pathname === '/support') {
      if (body.__tooLarge) return send(res, 413, { error: 'Слишком большое сообщение' });
      if (!supportAllowed(req.socket.remoteAddress)) return send(res, 429, { error: 'Слишком много сообщений, подождите минуту' });
      const msg = typeof body.text === 'string' ? body.text.trim() : '';
      if (msg.length < 3 || msg.length > 2000) return send(res, 400, { error: 'Сообщение должно быть от 3 до 2000 символов' });
      const nick = typeof body.nick === 'string' && NICK.test(body.nick) ? body.nick : 'неизвестно';
      const report = typeof body.report === 'string' ? body.report.slice(0, 3000) : '';
      const text = 'Поддержка NoX\nНик: ' + nick + '\n\n' + msg + (report ? '\n\n--- отчёт ---\n' + report : '');
      const ok = await sendTelegram(text);
      return ok ? send(res, 200, { ok: true }) : send(res, 502, { error: 'Не удалось отправить в Telegram' });
    }

    if (!me) return send(res, 401, { error: 'Нужен вход' });
    const u = ensureLists(db.users[me]);

    if (req.method === 'POST' && url.pathname === '/skin') {
      const buf = Buffer.from(String(body.png || ''), 'base64');
      const pngSig = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
      if (buf.length < 8 || !buf.subarray(0, 8).equals(pngSig)) return send(res, 400, { error: 'Нужен PNG-файл скина' });
      if (buf.length > 60000) return send(res, 413, { error: 'Скин слишком большой' });
      u.skin = buf.toString('base64'); u.skinV = Date.now(); save();
      return send(res, 200, { ok: true, skinV: u.skinV });
    }

    if (req.method === 'POST' && url.pathname === '/heartbeat') {
      u.lastSeen = Date.now();
      u.joinAddr = String(body.joinAddr || '').slice(0, 100);
      save();
      return send(res, 200, { ok: true });
    }

    // Sending a request. If the other player has already sent us one, the friendship is made at once.
    if (req.method === 'POST' && url.pathname === '/request') {
      const f = String(body.friend || '');
      if (f === me) return send(res, 400, { error: 'Нельзя добавить самого себя' });
      if (!db.users[f]) return send(res, 404, { error: 'Такого игрока нет' });
      const t = ensureLists(db.users[f]);
      if (u.friends.includes(f)) return send(res, 409, { error: 'Вы уже друзья' });
      if (u.outgoing.includes(f)) return send(res, 409, { error: 'Запрос уже отправлен' });
      if (u.incoming.includes(f)) {
        u.incoming = without(u.incoming, f); t.outgoing = without(t.outgoing, me);
        u.friends.push(f); t.friends.push(me);
        save(); return send(res, 200, { status: 'accepted' });
      }
      u.outgoing.push(f); t.incoming.push(me);
      pushNotice(f, 'friend_request', me + ' отправил запрос в друзья', me);
      save(); return send(res, 200, { status: 'sent' });
    }

    if (req.method === 'POST' && url.pathname === '/accept') {
      const f = String(body.friend || '');
      if (!u.incoming.includes(f) || !db.users[f]) return send(res, 404, { error: 'Такого запроса нет' });
      const t = ensureLists(db.users[f]);
      u.incoming = without(u.incoming, f); t.outgoing = without(t.outgoing, me);
      if (!u.friends.includes(f)) u.friends.push(f);
      if (!t.friends.includes(me)) t.friends.push(me);
      pushNotice(f, 'friend_accepted', me + ' принял запрос в друзья', me);
      save(); return send(res, 200, { ok: true });
    }

    if (req.method === 'POST' && url.pathname === '/decline') {
      const f = String(body.friend || '');
      u.incoming = without(u.incoming, f);
      if (db.users[f]) ensureLists(db.users[f]).outgoing = without(db.users[f].outgoing, me);
      save(); return send(res, 200, { ok: true });
    }

    if (req.method === 'POST' && url.pathname === '/cancel') {
      const f = String(body.friend || '');
      u.outgoing = without(u.outgoing, f);
      if (db.users[f]) ensureLists(db.users[f]).incoming = without(db.users[f].incoming, me);
      save(); return send(res, 200, { ok: true });
    }

    if (req.method === 'POST' && url.pathname === '/remove') {
      const f = String(body.friend || '');
      u.friends = without(u.friends, f);
      if (db.users[f]) ensureLists(db.users[f]).friends = without(db.users[f].friends, me);
      save(); return send(res, 200, { ok: true });
    }

    // Global chat: authenticated users can read the latest 100 messages and send short text messages.
    if (url.pathname === '/chat/global' && req.method === 'GET') {
      return send(res, 200, { messages: db.globalChat.slice(-100) });
    }
    if (url.pathname === '/chat/global' && req.method === 'POST') {
      const text = cleanMessage(body.text);
      if (!text) return send(res, 400, { error: 'Сообщение пустое' });
      if (!rateAllowed(me)) return send(res, 429, { error: 'Слишком часто. Подожди немного.' });
      const msg = { id: crypto.randomBytes(8).toString('hex'), from: me, text, ts: Date.now() };
      db.globalChat.push(msg);
      if (db.globalChat.length > 500) db.globalChat.splice(0, db.globalChat.length - 500);
      save(); return send(res, 200, { message: msg });
    }
    // Direct messages are available only between accepted friends.
    if (url.pathname === '/chat/direct' && (req.method === 'GET' || req.method === 'POST')) {
      const other = String(url.searchParams.get('with') || '');
      if (!NICK.test(other) || !areFriends(me, other)) return send(res, 403, { error: 'Личные сообщения доступны только друзьям' });
      const key = [me, other].sort().join(':');
      const messages = db.directChat[key] || (db.directChat[key] = []);
      if (req.method === 'GET') return send(res, 200, { messages: messages.slice(-100) });
      const text = cleanMessage(body.text);
      if (!text) return send(res, 400, { error: 'Сообщение пустое' });
      if (!rateAllowed(me)) return send(res, 429, { error: 'Слишком часто. Подожди немного.' });
      const msg = { id: crypto.randomBytes(8).toString('hex'), from: me, to: other, text, ts: Date.now() };
      messages.push(msg); if (messages.length > 500) messages.splice(0, messages.length - 500);
      pushNotice(other, 'direct_message', 'Новое сообщение от ' + me, me);
      save(); return send(res, 200, { message: msg });
    }
    if (req.method === 'GET' && url.pathname === '/notifications') {
      const list = db.notifications[me] || (db.notifications[me] = []);
      return send(res, 200, { notifications: list.slice(-50) });
    }
    if (req.method === 'POST' && url.pathname === '/notifications/read') {
      const list = db.notifications[me] || (db.notifications[me] = []);
      const ids = Array.isArray(body.ids) ? body.ids.map(String) : [];
      for (const n of list) if (!ids.length || ids.includes(n.id)) n.read = true;
      save(); return send(res, 200, { ok: true });
    }

    if (req.method === 'GET' && url.pathname === '/friends') {
      const now = Date.now();
      const friends = u.friends.filter((n) => db.users[n]).map((n) => {
        const f = db.users[n];
        const online = now - f.lastSeen < ONLINE_MS;
        return { nick: n, online, joinAddr: online ? f.joinAddr : '', skinV: f.skin ? f.skinV : 0 };   // address is shown only while online
      });
      return send(res, 200, { friends, incoming: u.incoming.filter((n) => db.users[n]), outgoing: u.outgoing.filter((n) => db.users[n]) });
    }

    return send(res, 404, { error: 'Нет такой страницы' });
  } catch (e) {
    return send(res, 500, { error: 'Ошибка сервера' });
  }
}).listen(PORT, () => console.log(`Wi-Fy friends server listening on port ${PORT}`));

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
let db = { users: Object.create(null) };
try {
  const loaded = JSON.parse(fs.readFileSync(DB_FILE, 'utf8'));
  db.users = Object.assign(Object.create(null), loaded.users || {});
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
function readBody(req) {
  return new Promise((resolve) => {
    let data = '';
    req.on('data', (c) => { data += c; if (data.length > 16384) req.destroy(); });
    req.on('end', () => { try { resolve(JSON.parse(data || '{}')); } catch (e) { resolve({}); } });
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

http.createServer(async (req, res) => {
  const url = new URL(req.url, 'http://localhost');
  const body = req.method === 'POST' ? await readBody(req) : {};
  const me = nickByToken(req.headers['x-token']);
  try {
    // health check for hosting (Render, etc.): answers 200 without a token
    if (req.method === 'GET' && url.pathname === '/health') return send(res, 200, { ok: true });

    if (req.method === 'POST' && url.pathname === '/register') {
      if (!NICK.test(body.nick || '')) return send(res, 400, { error: 'Ник: 3–16 символов, латиница, цифры или _' });
      if (typeof body.password !== 'string' || body.password.length < 4) return send(res, 400, { error: 'Пароль: минимум 4 символа' });
      if (db.users[body.nick]) return send(res, 409, { error: 'Такой ник уже занят' });
      const salt = crypto.randomBytes(8).toString('hex');
      const token = crypto.randomBytes(24).toString('hex');
      db.users[body.nick] = ensureLists({ salt, pass: hashPass(body.password, salt), token, joinAddr: '', lastSeen: 0 });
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

    if (!me) return send(res, 401, { error: 'Нужен вход' });
    const u = ensureLists(db.users[me]);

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
      save(); return send(res, 200, { status: 'sent' });
    }

    if (req.method === 'POST' && url.pathname === '/accept') {
      const f = String(body.friend || '');
      if (!u.incoming.includes(f) || !db.users[f]) return send(res, 404, { error: 'Такого запроса нет' });
      const t = ensureLists(db.users[f]);
      u.incoming = without(u.incoming, f); t.outgoing = without(t.outgoing, me);
      if (!u.friends.includes(f)) u.friends.push(f);
      if (!t.friends.includes(me)) t.friends.push(me);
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

    if (req.method === 'GET' && url.pathname === '/friends') {
      const now = Date.now();
      const friends = u.friends.filter((n) => db.users[n]).map((n) => {
        const f = db.users[n];
        const online = now - f.lastSeen < ONLINE_MS;
        return { nick: n, online, joinAddr: online ? f.joinAddr : '' };   // address is shown only while online
      });
      return send(res, 200, { friends, incoming: u.incoming.filter((n) => db.users[n]), outgoing: u.outgoing.filter((n) => db.users[n]) });
    }

    return send(res, 404, { error: 'Нет такой страницы' });
  } catch (e) {
    return send(res, 500, { error: 'Ошибка сервера' });
  }
}).listen(PORT, () => console.log(`Wi-Fy friends server listening on port ${PORT}`));

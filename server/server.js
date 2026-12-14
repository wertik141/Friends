
'use strict';

// ==========================================
// NoX Friends Server
// Node.js 18+
// Render compatible - no external packages
// ==========================================

const http = require('http');
const https = require('https');
const fs = require('fs');
const crypto = require('crypto');

const PORT = Number(process.env.PORT) || 3000;
const DB_FILE = process.env.DB_FILE || __dirname + '/data.json';

const ONLINE_MS = 90 * 1000;
const NICK = /^[A-Za-z0-9_]{3,16}$/;

// ==========================================
// DATABASE
// ==========================================

let db = { users: Object.create(null) };

try {
  const loaded = JSON.parse(fs.readFileSync(DB_FILE, 'utf8'));
  db.users = Object.assign(Object.create(null), loaded.users || {});
} catch (e) {
  console.log('Creating new database');
}

let saveTimer = null;

function save() {
  if (saveTimer) return;

  saveTimer = setTimeout(() => {
    saveTimer = null;

    fs.writeFile(DB_FILE, JSON.stringify(db), (err) => {
      if (err) console.error('Database save error:', err.message);
    });
  }, 1000);
}

function hashPass(pass, salt) {
  return crypto.createHash('sha256')
    .update(salt + pass)
    .digest('hex');
}

function send(res, code, obj) {
  if (res.writableEnded) return;

  res.writeHead(code, {
    'Content-Type': 'application/json; charset=utf-8'
  });

  res.end(JSON.stringify(obj));
}

function readBody(req) {
  return new Promise((resolve) => {
    let data = '';
    let tooLarge = false;

    req.on('data', chunk => {
      if (tooLarge) return;

      data += chunk;

      if (data.length > 300000) {
        tooLarge = true;
        data = '';
      }
    });

    req.on('end', () => {
      if (tooLarge) {
        return resolve({ __tooLarge: true });
      }

      try {
        resolve(JSON.parse(data || '{}'));
      } catch {
        resolve({});
      }
    });

    req.on('error', () => resolve({}));
  });
}

function nickByToken(token) {
  if (!token) return null;

  for (const nick of Object.keys(db.users)) {
    if (db.users[nick].token === token) return nick;
  }

  return null;
}

function ensureLists(u) {
  u.friends = u.friends || [];
  u.incoming = u.incoming || [];
  u.outgoing = u.outgoing || [];

  return u;
}

const without = (list, nick) =>
  list.filter(n => n !== nick);

// ==========================================
// TELEGRAM CONFIGURATION
// ==========================================

const TG_TOKEN = process.env.TG_TOKEN || '';
const TG_CHAT_ID = process.env.TG_CHAT_ID || '';
const TG_API = process.env.TG_API || 'https://api.telegram.org';
const TG_WEBHOOK_SECRET = process.env.TG_WEBHOOK_SECRET || '';

const supportHits = new Map();

// Avoid processing the same Telegram update twice
const processedUpdates = new Set();

function supportAllowed(ip) {
  const now = Date.now();

  const arr = (supportHits.get(ip) || [])
    .filter(t => now - t < 60000);

  if (arr.length >= 5) {
    supportHits.set(ip, arr);
    return false;
  }

  arr.push(now);
  supportHits.set(ip, arr);

  return true;
}

// ==========================================
// SEND TELEGRAM MESSAGE
// ==========================================

function sendTelegramTo(chatId, text) {
  return new Promise(resolve => {
    if (!TG_TOKEN || !chatId) {
      console.error('Telegram configuration missing');
      return resolve(false);
    }

    let url;

    try {
      url = new URL(
        '/bot' + TG_TOKEN + '/sendMessage',
        TG_API
      );
    } catch {
      return resolve(false);
    }

    const body = JSON.stringify({
      chat_id: String(chatId),
      text: String(text).slice(0, 4000)
    });

    const lib = url.protocol === 'https:' ? https : http;

    const request = lib.request(url, {
      method: 'POST',
      headers: {
        'Content-Type': 'application/json',
        'Content-Length': Buffer.byteLength(body)
      }
    }, response => {
      let data = '';

      response.on('data', chunk => data += chunk);

      response.on('end', () => {
        try {
          const result = JSON.parse(data);

          if (!result.ok) {
            console.error('Telegram API error:', result.description);
          }

          resolve(response.statusCode === 200 && result.ok === true);
        } catch {
          resolve(false);
        }
      });
    });

    request.on('error', error => {
      console.error('Telegram request error:', error.message);
      resolve(false);
    });

    request.setTimeout(10000, () => {
      request.destroy();
      resolve(false);
    });

    request.end(body);
  });
}

function sendTelegram(text) {
  return sendTelegramTo(TG_CHAT_ID, text);
}

// ==========================================
// TELEGRAM WEBHOOK
// ==========================================

async function handleTelegramWebhook(req, res, body) {

  // Check secret token
  if (
    !TG_WEBHOOK_SECRET ||
    req.headers['x-telegram-bot-api-secret-token'] !== TG_WEBHOOK_SECRET
  ) {
    console.error('Webhook secret verification failed');

    return send(res, 403, {
      ok: false,
      error: 'Invalid webhook secret'
    });
  }

  // Check update ID
  const updateId = body.update_id;

  if (updateId !== undefined) {
    if (processedUpdates.has(updateId)) {
      return send(res, 200, { ok: true });
    }
  }

  const message = body.message || body.edited_message;

  if (!message || !message.chat) {
    return send(res, 200, { ok: true });
  }

  // Only private chats
  if (message.chat.type !== 'private') {
    return send(res, 200, { ok: true });
  }

  // Ignore owner messages
  if (String(message.chat.id) === String(TG_CHAT_ID)) {
    return send(res, 200, { ok: true });
  }

  const user = message.from || {};

  const name = [
    user.first_name,
    user.last_name
  ].filter(Boolean).join(' ') || 'Без имени';

  const username = user.username
    ? '@' + user.username
    : 'Не указан';

  const messageText =
    message.text ||
    message.caption ||
    '[Сообщение без текста]';

  const notification =
    '📩 НОВОЕ СООБЩЕНИЕ БОТУ NOX\n\n' +
    '👤 Имя: ' + name + '\n' +
    '🔗 Username: ' + username + '\n' +
    '🆔 Telegram ID: ' + String(user.id || message.chat.id) +
    '\n\n💬 Сообщение:\n' +
    String(messageText).slice(0, 3500);

  const delivered = await sendTelegram(notification);

  if (!delivered) {
    console.error('Could not forward Telegram message');

    return send(res, 500, {
      ok: false,
      error: 'Forwarding failed'
    });
  }

  if (updateId !== undefined) {
    processedUpdates.add(updateId);

    if (processedUpdates.size > 1000) {
      const oldest = processedUpdates.values().next().value;
      processedUpdates.delete(oldest);
    }
  }

  console.log('Telegram message forwarded:', username);

  return send(res, 200, { ok: true });
}

// ==========================================
// HTTP SERVER
// ==========================================

const server = http.createServer(async (req, res) => {

  const url = new URL(req.url, 'http://localhost');

  // Webhook is processed before normal user authentication
  // This is important: Telegram does not send X-Token.
  if (
    req.method === 'POST' &&
    url.pathname === '/telegram-webhook'
  ) {
    const webhookBody = await readBody(req);

    if (webhookBody.__tooLarge) {
      return send(res, 413, { error: 'Request too large' });
    }

    try {
      return await handleTelegramWebhook(req, res, webhookBody);
    } catch (error) {
      console.error('Webhook error:', error.message);

      return send(res, 500, {
        error: 'Webhook processing failed'
      });
    }
  }

  const body = req.method === 'POST'
    ? await readBody(req)
    : {};

  if (body.__tooLarge) {
    return send(res, 413, {
      error: 'Слишком большой запрос'
    });
  }

  const me = nickByToken(req.headers['x-token']);

  try {

    // HEALTH
    if (req.method === 'GET' && url.pathname === '/health') {
      return send(res, 200, {
        ok: true,
        server: 'NoX Friends',
        telegram: Boolean(TG_TOKEN && TG_CHAT_ID)
      });
    }

    // REGISTER
    if (req.method === 'POST' && url.pathname === '/register') {

      if (!NICK.test(body.nick || '')) {
        return send(res, 400, {
          error: 'Ник: 3–16 символов, латиница, цифры или _'
        });
      }

      if (
        typeof body.password !== 'string' ||
        body.password.length < 4
      ) {
        return send(res, 400, {
          error: 'Пароль: минимум 4 символа'
        });
      }

      if (db.users[body.nick]) {
        return send(res, 409, {
          error: 'Такой ник уже занят'
        });
      }

      const salt = crypto.randomBytes(8).toString('hex');
      const token = crypto.randomBytes(24).toString('hex');

      db.users[body.nick] = ensureLists({
        salt,
        pass: hashPass(body.password, salt),
        token,
        joinAddr: '',
        lastSeen: 0
      });

      save();

      return send(res, 200, { token });
    }

    // LOGIN
    if (req.method === 'POST' && url.pathname === '/login') {

      const u = db.users[body.nick];

      if (
        !u ||
        u.pass !== hashPass(String(body.password || ''), u.salt)
      ) {
        return send(res, 401, {
          error: 'Неверный ник или пароль'
        });
      }

      u.token = crypto.randomBytes(24).toString('hex');

      save();

      return send(res, 200, {
        token: u.token
      });
    }

    // GET SKIN
    if (
      req.method === 'GET' &&
      url.pathname.startsWith('/skin/')
    ) {

      const skinNick = decodeURIComponent(url.pathname.slice(6));

      const su = NICK.test(skinNick)
        ? db.users[skinNick]
        : null;

      if (!su || !su.skin) {
        return send(res, 404, {
          error: 'Нет скина'
        });
      }

      res.writeHead(200, {
        'Content-Type': 'image/png',
        'Cache-Control': 'public, max-age=300'
      });

      return res.end(Buffer.from(su.skin, 'base64'));
    }

    // SUPPORT FROM LAUNCHER
    if (req.method === 'POST' && url.pathname === '/support') {

      if (!supportAllowed(req.socket.remoteAddress)) {
        return send(res, 429, {
          error: 'Слишком много сообщений, подождите минуту'
        });
      }

      const msg = typeof body.text === 'string'
        ? body.text.trim()
        : '';

      if (msg.length < 3 || msg.length > 2000) {
        return send(res, 400, {
          error: 'Сообщение должно быть от 3 до 2000 символов'
        });
      }

      const nick =
        typeof body.nick === 'string' && NICK.test(body.nick)
          ? body.nick
          : 'неизвестно';

      const report = typeof body.report === 'string'
        ? body.report.slice(0, 3000)
        : '';

      const text =
        '📩 Поддержка NoX\n' +
        'Ник: ' + nick +
        '\n\n' + msg +
        (report ? '\n\n--- отчёт ---\n' + report : '');

      const ok = await sendTelegram(text);

      return ok
        ? send(res, 200, { ok: true })
        : send(res, 502, {
            error: 'Не удалось отправить в Telegram'
          });
    }

    // AUTHENTICATION
    if (!me) {
      return send(res, 401, {
        error: 'Нужен вход'
      });
    }

    const u = ensureLists(db.users[me]);

    // UPLOAD SKIN
    if (req.method === 'POST' && url.pathname === '/skin') {

      const buf = Buffer.from(String(body.png || ''), 'base64');

      const pngSig = Buffer.from([
        0x89, 0x50, 0x4e, 0x47,
        0x0d, 0x0a, 0x1a, 0x0a
      ]);

      if (
        buf.length < 8 ||
        !buf.subarray(0, 8).equals(pngSig)
      ) {
        return send(res, 400, {
          error: 'Нужен PNG-файл скина'
        });
      }

      if (buf.length > 60000) {
        return send(res, 413, {
          error: 'Скин слишком большой'
        });
      }

      u.skin = buf.toString('base64');
      u.skinV = Date.now();

      save();

      return send(res, 200, {
        ok: true,
        skinV: u.skinV
      });
    }

    // HEARTBEAT
    if (req.method === 'POST' && url.pathname === '/heartbeat') {

      u.lastSeen = Date.now();
      u.joinAddr = String(body.joinAddr || '').slice(0, 100);

      save();

      return send(res, 200, { ok: true });
    }

    // FRIEND REQUEST
    if (req.method === 'POST' && url.pathname === '/request') {

      const f = String(body.friend || '');

      if (f === me) {
        return send(res, 400, {
          error: 'Нельзя добавить самого себя'
        });
      }

      if (!db.users[f]) {
        return send(res, 404, {
          error: 'Такого игрока нет'
        });
      }

      const t = ensureLists(db.users[f]);

      if (u.friends.includes(f)) {
        return send(res, 409, {
          error: 'Вы уже друзья'
        });
      }

      if (u.outgoing.includes(f)) {
        return send(res, 409, {
          error: 'Запрос уже отправлен'
        });
      }

      if (u.incoming.includes(f)) {

        u.incoming = without(u.incoming, f);
        t.outgoing = without(t.outgoing, me);

        u.friends.push(f);
        t.friends.push(me);

        save();

        return send(res, 200, {
          status: 'accepted'
        });
      }

      u.outgoing.push(f);
      t.incoming.push(me);

      save();

      return send(res, 200, {
        status: 'sent'
      });
    }

    // ACCEPT FRIEND
    if (req.method === 'POST' && url.pathname === '/accept') {

      const f = String(body.friend || '');

      if (!u.incoming.includes(f) || !db.users[f]) {
        return send(res, 404, {
          error: 'Такого запроса нет'
        });
      }

      const t = ensureLists(db.users[f]);

      u.incoming = without(u.incoming, f);
      t.outgoing = without(t.outgoing, me);

      if (!u.friends.includes(f)) u.friends.push(f);
      if (!t.friends.includes(me)) t.friends.push(me);

      save();

      return send(res, 200, { ok: true });
    }

    // DECLINE FRIEND
    if (req.method === 'POST' && url.pathname === '/decline') {

      const f = String(body.friend || '');

      u.incoming = without(u.incoming, f);

      if (db.users[f]) {
        ensureLists(db.users[f]).outgoing =
          without(db.users[f].outgoing, me);
      }

      save();

      return send(res, 200, { ok: true });
    }

    // CANCEL FRIEND REQUEST
    if (req.method === 'POST' && url.pathname === '/cancel') {

      const f = String(body.friend || '');

      u.outgoing = without(u.outgoing, f);

      if (db.users[f]) {
        ensureLists(db.users[f]).incoming =
          without(db.users[f].incoming, me);
      }

      save();

      return send(res, 200, { ok: true });
    }

    // REMOVE FRIEND
    if (req.method === 'POST' && url.pathname === '/remove') {

      const f = String(body.friend || '');

      u.friends = without(u.friends, f);

      if (db.users[f]) {
        ensureLists(db.users[f]).friends =
          without(db.users[f].friends, me);
      }

      save();

      return send(res, 200, { ok: true });
    }

    // FRIENDS LIST
    if (req.method === 'GET' && url.pathname === '/friends') {

      const now = Date.now();

      const friends = u.friends
        .filter(n => db.users[n])
        .map(n => {

          const f = db.users[n];
          const online = now - f.lastSeen < ONLINE_MS;

          return {
            nick: n,
            online,
            joinAddr: online ? f.joinAddr : '',
            skinV: f.skin ? f.skinV : 0
          };
        });

      return send(res, 200, {
        friends,
        incoming: u.incoming.filter(n => db.users[n]),
        outgoing: u.outgoing.filter(n => db.users[n])
      });
    }

    // UNKNOWN ROUTE
    return send(res, 404, {
      error: 'Нет такой страницы'
    });

  } catch (error) {

    console.error('Server error:', error);

    return send(res, 500, {
      error: 'Ошибка сервера'
    });
  }

});

// ==========================================
// START SERVER
// ==========================================

server.listen(PORT, () => {
  console.log('=================================');
  console.log('NoX Friends Server started');
  console.log('Port:', PORT);
  console.log('Telegram configured:', Boolean(TG_TOKEN && TG_CHAT_ID));
  console.log('Webhook secret configured:', Boolean(TG_WEBHOOK_SECRET));
  console.log('=================================');
});


// ==========================================
// NoX Friends — Server + Telegram Bot
// Node.js 18+
// Без дополнительных npm-пакетов
// ==========================================

const http = require('http');
const fs = require('fs');
const crypto = require('crypto');

const PORT = Number(process.env.PORT) || 3000;
const DB_FILE = process.env.DB_FILE || __dirname + '/data.json';

const TG_TOKEN = process.env.TG_TOKEN || '';
const TG_CHAT_ID = process.env.TG_CHAT_ID || '';
const TG_API = process.env.TG_API || 'https://api.telegram.org';
const TG_WEBHOOK_SECRET = process.env.TG_WEBHOOK_SECRET || '';
const BOT_IMAGE = process.env.BOT_IMAGE || '';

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
  console.log('Database will be created on first save.');
}

let saveTimer = null;

function save() {
  if (saveTimer) return;

  saveTimer = setTimeout(() => {
    saveTimer = null;

    fs.writeFile(DB_FILE, JSON.stringify(db), err => {
      if (err) console.error('Database save error:', err.message);
    });
  }, 1000);
}

function hashPass(pass, salt) {
  return crypto
    .createHash('sha256')
    .update(salt + pass)
    .digest('hex');
}

function send(res, code, obj) {
  res.writeHead(code, {
    'Content-Type': 'application/json; charset=utf-8',
    'Cache-Control': 'no-store'
  });

  res.end(JSON.stringify(obj));
}

function readBody(req) {
  return new Promise(resolve => {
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
      } catch (e) {
        resolve({});
      }
    });

    req.on('error', () => resolve({}));
  });
}

function nickByToken(token) {
  if (!token) return null;

  for (const nick of Object.keys(db.users)) {
    if (db.users[nick].token === token) {
      return nick;
    }
  }

  return null;
}

function ensureLists(user) {
  user.friends = user.friends || [];
  user.incoming = user.incoming || [];
  user.outgoing = user.outgoing || [];

  return user;
}

const without = (list, nick) =>
  list.filter(n => n !== nick);

// ==========================================
// TELEGRAM API
// ==========================================

function telegramRequest(method, data) {
  return new Promise(resolve => {
    if (!TG_TOKEN) {
      return resolve({
        ok: false,
        description: 'TG_TOKEN is missing'
      });
    }

    let url;

    try {
      url = new URL(
        '/bot' + TG_TOKEN + '/' + method,
        TG_API
      );
    } catch (e) {
      return resolve({ ok: false });
    }

    const body = JSON.stringify(data);

    const lib = url.protocol === 'https:'
      ? require('https')
      : require('http');

    const request = lib.request(url, {
      method: 'POST',
      headers: {
        'Content-Type': 'application/json',
        'Content-Length': Buffer.byteLength(body)
      }
    }, response => {
      let result = '';

      response.on('data', chunk => {
        result += chunk;
      });

      response.on('end', () => {
        try {
          resolve(JSON.parse(result));
        } catch (e) {
          resolve({ ok: false });
        }
      });
    });

    request.on('error', err => {
      console.error('Telegram API error:', err.message);
      resolve({ ok: false });
    });

    request.setTimeout(10000, () => {
      request.destroy();
    });

    request.end(body);
  });
}

async function sendTelegram(text) {
  if (!TG_CHAT_ID) return false;

  const result = await telegramRequest('sendMessage', {
    chat_id: TG_CHAT_ID,
    text: String(text).slice(0, 4000)
  });

  if (!result.ok) {
    console.error(
      'Telegram sendMessage failed:',
      result.description || 'Unknown error'
    );
  }

  return result.ok === true;
}

function escapeHtml(value) {
  return String(value || '').replace(/[&<>"']/g, ch => ({
    '&': '&amp;',
    '<': '&lt;',
    '>': '&gt;',
    '"': '&quot;',
    "'": '&#39;'
  })[ch]);
}

// ==========================================
// TELEGRAM BOT MENU
// ==========================================

const userStates = new Map();
const processedUpdates = new Set();

function mainMenuKeyboard() {
  return {
    inline_keyboard: [
      [
        {
          text: '🛠 Написать в поддержку',
          callback_data: 'support'
        }
      ],
      [
        {
          text: '💡 Предложить идею',
          callback_data: 'idea'
        }
      ]
    ]
  };
}

async function botStart(chatId, firstName) {
  const caption =
    '🌌 <b>Добро пожаловать в NoX Friends!</b>\n\n' +
    'Привет, ' + escapeHtml(firstName || 'друг') + '!\n\n' +
    'Здесь ты можешь обратиться в поддержку ' +
    'или предложить новую функцию для NoX.\n\n' +
    'Выбери нужный раздел ниже 👇';

  const keyboard = mainMenuKeyboard();

  // Если задана ссылка на картинку — отправляем фото.
  if (BOT_IMAGE) {
    const photo = await telegramRequest('sendPhoto', {
      chat_id: chatId,
      photo: BOT_IMAGE,
      caption,
      parse_mode: 'HTML',
      reply_markup: keyboard
    });

    if (photo.ok) return true;

    console.error(
      'Photo error, using text menu:',
      photo.description || 'Unknown error'
    );
  }

  // Если картинки нет или Telegram её не принял,
  // меню всё равно отправляется.
  const message = await telegramRequest('sendMessage', {
    chat_id: chatId,
    text: caption,
    parse_mode: 'HTML',
    reply_markup: keyboard
  });

  return message.ok === true;
}

// ==========================================
// BOT UPDATE HANDLER
// ==========================================

async function handleBotUpdate(update) {
  if (!update || typeof update !== 'object') return;

  // Обработка нажатий на inline-кнопки.
  if (update.callback_query) {
    const query = update.callback_query;
    const chat = query.message && query.message.chat;

    const chatId = chat && chat.id;
    const userId = query.from && query.from.id;
    const action = query.data;

    await telegramRequest('answerCallbackQuery', {
      callback_query_id: query.id
    });

    if (!chatId || !userId || chat.type !== 'private') {
      return;
    }

    // Возврат в меню.
    if (action === 'back') {
      userStates.delete(userId);

      await botStart(
        chatId,
        query.from.first_name
      );

      return;
    }

    // Поддержка или предложение идеи.
    if (action === 'support' || action === 'idea') {
      userStates.set(userId, action);

      const prompt = action === 'support'
        ? '🛠 <b>Поддержка NoX</b>\n\n' +
          'Опиши проблему одним сообщением. ' +
          'Мы получим обращение и проверим его.'
        : '💡 <b>Предложить идею</b>\n\n' +
          'Напиши, какую функцию или улучшение ' +
          'ты хотел бы увидеть в NoX Friends.';

      await telegramRequest('sendMessage', {
        chat_id: chatId,
        text: prompt,
        parse_mode: 'HTML',
        reply_markup: {
          force_reply: true,
          input_field_placeholder: action === 'support'
            ? 'Опиши проблему...'
            : 'Напиши свою идею...'
        }
      });
    }

    return;
  }

  const message = update.message;

  if (
    !message ||
    !message.chat ||
    message.chat.type !== 'private' ||
    !message.from
  ) {
    return;
  }

  const chatId = message.chat.id;
  const userId = message.from.id;

  const text = String(
    message.text || message.caption || ''
  ).trim();

  // Не обрабатываем сообщения владельца,
  // отправленные в его собственный чат.
  if (String(chatId) === String(TG_CHAT_ID)) {
    return;
  }

  // Команда /start.
  if (text === '/start' || text.startsWith('/start ')) {
    userStates.delete(userId);

    await botStart(
      chatId,
      message.from.first_name
    );

    return;
  }

  // Команда отмены.
  if (text === '/cancel') {
    userStates.delete(userId);

    await telegramRequest('sendMessage', {
      chat_id: chatId,
      text: 'Действие отменено. Чтобы открыть меню, отправь /start.'
    });

    return;
  }

  const state = userStates.get(userId);

  if (!state) {
    await telegramRequest('sendMessage', {
      chat_id: chatId,
      text: 'Чтобы начать, нажми /start и выбери нужный раздел.'
    });

    return;
  }

  if (text.length < 3 || text.length > 2000) {
    await telegramRequest('sendMessage', {
      chat_id: chatId,
      text: '⚠️ Сообщение должно содержать от 3 до 2000 символов. Попробуй ещё раз.'
    });

    return;
  }

  const kind = state === 'support'
    ? '🛠 ОБРАЩЕНИЕ В ПОДДЕРЖКУ'
    : '💡 ПРЕДЛОЖЕНИЕ ИДЕИ';

  const username = message.from.username
    ? '@' + message.from.username
    : 'не указан';

  const report =
    kind + '\n\n' +
    'Имя: ' + (message.from.first_name || 'не указано') + '\n' +
    'Username: ' + username + '\n' +
    'Telegram ID: ' + userId + '\n\n' +
    text;

  const sent = await sendTelegram(report);

  if (!sent) {
    await telegramRequest('sendMessage', {
      chat_id: chatId,
      text: '❌ Не удалось отправить сообщение. Попробуй немного позже.'
    });

    return;
  }

  userStates.delete(userId);

  await telegramRequest('sendMessage', {
    chat_id: chatId,
    text:
      '✅ <b>Спасибо за сообщение!</b>\n\n' +
      'Твоё обращение отправлено и находится на проверке.\n\n' +
      'Мы рассмотрим его. Спасибо, что помогаешь развивать NoX Friends! 🌟',
    parse_mode: 'HTML',
    reply_markup: {
      inline_keyboard: [
        [
          {
            text: '↩️ Вернуться в меню',
            callback_data: 'back'
          }
        ]
      ]
    }
  });
}

// ==========================================
// SUPPORT RATE LIMIT
// ==========================================

const supportHits = new Map();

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
// HTTP SERVER
// ==========================================

http.createServer(async (req, res) => {
  const url = new URL(req.url, 'http://localhost');

  const body = req.method === 'POST'
    ? await readBody(req)
    : {};

  if (body.__tooLarge) {
    return send(res, 413, {
      error: 'Слишком большой запрос'
    });
  }

  try {

    // --------------------------------------
    // HEALTH
    // --------------------------------------

    if (
      req.method === 'GET' &&
      url.pathname === '/health'
    ) {
      return send(res, 200, {
        ok: true,
        server: 'NoX Friends',
        telegram: Boolean(TG_TOKEN && TG_CHAT_ID),
        webhookSecret: Boolean(TG_WEBHOOK_SECRET)
      });
    }

    // --------------------------------------
    // TELEGRAM WEBHOOK
    // ВАЖНО: находится до авторизации!
    // --------------------------------------

    if (
      req.method === 'POST' &&
      url.pathname === '/telegram-webhook'
    ) {
      const suppliedSecret =
        req.headers['x-telegram-bot-api-secret-token'];

      if (
        !TG_WEBHOOK_SECRET ||
        suppliedSecret !== TG_WEBHOOK_SECRET
      ) {
        return send(res, 403, {
          error: 'Forbidden'
        });
      }

      // Защита от повторной обработки update.
      if (Number.isInteger(body.update_id)) {
        if (processedUpdates.has(body.update_id)) {
          return send(res, 200, {
            ok: true,
            duplicate: true
          });
        }

        processedUpdates.add(body.update_id);

        if (processedUpdates.size > 2000) {
          const oldest = processedUpdates.values().next().value;
          processedUpdates.delete(oldest);
        }
      }

      try {
        await handleBotUpdate(body);

        return send(res, 200, {
          ok: true
        });
      } catch (err) {
        console.error('Webhook error:', err);

        return send(res, 500, {
          error: 'Webhook handler error'
        });
      }
    }

    // --------------------------------------
    // USER AUTH
    // --------------------------------------

    const me = nickByToken(
      req.headers['x-token']
    );

    // --------------------------------------
    // REGISTER
    // --------------------------------------

    if (
      req.method === 'POST' &&
      url.pathname === '/register'
    ) {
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

      return send(res, 200, {
        token
      });
    }

    // --------------------------------------
    // LOGIN
    // --------------------------------------

    if (
      req.method === 'POST' &&
      url.pathname === '/login'
    ) {
      const user = db.users[body.nick];

      if (
        !user ||
        user.pass !== hashPass(
          String(body.password || ''),
          user.salt
        )
      ) {
        return send(res, 401, {
          error: 'Неверный ник или пароль'
        });
      }

      user.token = crypto.randomBytes(24).toString('hex');

      save();

      return send(res, 200, {
        token: user.token
      });
    }

    // --------------------------------------
    // PUBLIC SKIN
    // --------------------------------------

    if (
      req.method === 'GET' &&
      url.pathname.startsWith('/skin/')
    ) {
      const skinNick = decodeURIComponent(
        url.pathname.slice(6)
      );

      const skinUser = NICK.test(skinNick)
        ? db.users[skinNick]
        : null;

      if (!skinUser || !skinUser.skin) {
        return send(res, 404, {
          error: 'Нет скина'
        });
      }

      res.writeHead(200, {
        'Content-Type': 'image/png',
        'Cache-Control': 'public, max-age=300'
      });

      return res.end(
        Buffer.from(skinUser.skin, 'base64')
      );
    }

    // --------------------------------------
    // LAUNCHER SUPPORT
    // --------------------------------------

    if (
      req.method === 'POST' &&
      url.pathname === '/support'
    ) {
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
        typeof body.nick === 'string' &&
        NICK.test(body.nick)
          ? body.nick
          : 'неизвестно';

      const report =
        typeof body.report === 'string'
          ? body.report.slice(0, 3000)
          : '';

      const text =
        'Поддержка NoX\n' +
        'Ник: ' + nick + '\n\n' +
        msg +
        (report ? '\n\n--- отчёт ---\n' + report : '');

      const ok = await sendTelegram(text);

      return ok
        ? send(res, 200, { ok: true })
        : send(res, 502, {
            error: 'Не удалось отправить в Telegram'
          });
    }

    // --------------------------------------
    // AUTH REQUIRED BELOW
    // --------------------------------------

    if (!me) {
      return send(res, 401, {
        error: 'Нужен вход'
      });
    }

    const user = ensureLists(db.users[me]);

    // --------------------------------------
    // UPLOAD SKIN
    // --------------------------------------

    if (
      req.method === 'POST' &&
      url.pathname === '/skin'
    ) {
      const buf = Buffer.from(
        String(body.png || ''),
        'base64'
      );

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

      user.skin = buf.toString('base64');
      user.skinV = Date.now();

      save();

      return send(res, 200, {
        ok: true,
        skinV: user.skinV
      });
    }

    // --------------------------------------
    // HEARTBEAT
    // --------------------------------------

    if (
      req.method === 'POST' &&
      url.pathname === '/heartbeat'
    ) {
      user.lastSeen = Date.now();

      user.joinAddr = String(
        body.joinAddr || ''
      ).slice(0, 100);

      save();

      return send(res, 200, {
        ok: true
      });
    }

    // --------------------------------------
    // FRIEND REQUEST
    // --------------------------------------

    if (
      req.method === 'POST' &&
      url.pathname === '/request'
    ) {
      const friend = String(body.friend || '');

      if (friend === me) {
        return send(res, 400, {
          error: 'Нельзя добавить самого себя'
        });
      }

      if (!db.users[friend]) {
        return send(res, 404, {
          error: 'Такого игрока нет'
        });
      }

      const target = ensureLists(
        db.users[friend]
      );

      if (user.friends.includes(friend)) {
        return send(res, 409, {
          error: 'Вы уже друзья'
        });
      }

      if (user.outgoing.includes(friend)) {
        return send(res, 409, {
          error: 'Запрос уже отправлен'
        });
      }

      if (user.incoming.includes(friend)) {
        user.incoming = without(
          user.incoming,
          friend
        );

        target.outgoing = without(
          target.outgoing,
          me
        );

        user.friends.push(friend);
        target.friends.push(me);

        save();

        return send(res, 200, {
          status: 'accepted'
        });
      }

      user.outgoing.push(friend);
      target.incoming.push(me);

      save();

      return send(res, 200, {
        status: 'sent'
      });
    }

    // --------------------------------------
    // ACCEPT FRIEND
    // --------------------------------------

    if (
      req.method === 'POST' &&
      url.pathname === '/accept'
    ) {
      const friend = String(body.friend || '');

      if (
        !user.incoming.includes(friend) ||
        !db.users[friend]
      ) {
        return send(res, 404, {
          error: 'Такого запроса нет'
        });
      }

      const target = ensureLists(
        db.users[friend]
      );

      user.incoming = without(
        user.incoming,
        friend
      );

      target.outgoing = without(
        target.outgoing,
        me
      );

      if (!user.friends.includes(friend)) {
        user.friends.push(friend);
      }

      if (!target.friends.includes(me)) {
        target.friends.push(me);
      }

      save();

      return send(res, 200, {
        ok: true
      });
    }

    // --------------------------------------
    // DECLINE FRIEND
    // --------------------------------------

    if (
      req.method === 'POST' &&
      url.pathname === '/decline'
    ) {
      const friend = String(body.friend || '');

      user.incoming = without(
        user.incoming,
        friend
      );

      if (db.users[friend]) {
        ensureLists(db.users[friend]).outgoing =
          without(
            ensureLists(db.users[friend]).outgoing,
            me
          );
      }

      save();

      return send(res, 200, {
        ok: true
      });
    }

    // --------------------------------------
    // CANCEL REQUEST
    // --------------------------------------

    if (
      req.method === 'POST' &&
      url.pathname === '/cancel'
    ) {
      const friend = String(body.friend || '');

      user.outgoing = without(
        user.outgoing,
        friend
      );

      if (db.users[friend]) {
        ensureLists(db.users[friend]).incoming =
          without(
            ensureLists(db.users[friend]).incoming,
            me
          );
      }

      save();

      return send(res, 200, {
        ok: true
      });
    }

    // --------------------------------------
    // REMOVE FRIEND
    // --------------------------------------

    if (
      req.method === 'POST' &&
      url.pathname === '/remove'
    ) {
      const friend = String(body.friend || '');

      user.friends = without(
        user.friends,
        friend
      );

      if (db.users[friend]) {
        ensureLists(db.users[friend]).friends =
          without(
            ensureLists(db.users[friend]).friends,
            me
          );
      }

      save();

      return send(res, 200, {
        ok: true
      });
    }

    // --------------------------------------
    // FRIENDS LIST
    // --------------------------------------

    if (
      req.method === 'GET' &&
      url.pathname === '/friends'
    ) {
      const now = Date.now();

      const friends = user.friends
        .filter(nick => db.users[nick])
        .map(nick => {
          const friend = db.users[nick];

          const online =
            now - friend.lastSeen < ONLINE_MS;

          return {
            nick,
            online,
            joinAddr: online ? friend.joinAddr : '',
            skinV: friend.skin ? friend.skinV : 0
          };
        });

      return send(res, 200, {
        friends,
        incoming: user.incoming.filter(
          nick => db.users[nick]
        ),
        outgoing: user.outgoing.filter(
          nick => db.users[nick]
        )
      });
    }

    return send(res, 404, {
      error: 'Нет такой страницы'
    });

  } catch (err) {
    console.error('Server error:', err);

    return send(res, 500, {
      error: 'Ошибка сервера'
    });
  }

}).listen(PORT, () => {
  console.log('=================================');
  console.log('NoX Friends server listening on port ' + PORT);
  console.log('Telegram configured: ' + Boolean(TG_TOKEN && TG_CHAT_ID));
  console.log('Webhook secret configured: ' + Boolean(TG_WEBHOOK_SECRET));
  console.log('Bot image configured: ' + Boolean(BOT_IMAGE));
  console.log('=================================');
});

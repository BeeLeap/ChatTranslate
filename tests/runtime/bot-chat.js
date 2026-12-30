// Test-only Bedrock client bot: joins a local offline-mode server and sends scripted chat.
// Requires Node.js >= 24 and `npm install bedrock-protocol@3.62.0` (see tests/runtime/README.md).
const bedrock = require('bedrock-protocol');

const arg = (name, fallback) => {
  const i = process.argv.indexOf(`--${name}`);
  return i >= 0 && process.argv[i + 1] !== undefined ? process.argv[i + 1] : fallback;
};

const options = {
  host: arg('host', '127.0.0.1'),
  port: Number(arg('port', '19132')),
  username: arg('username', 'BotAlice'),
  version: arg('version', '1.26.60'),
  count: Number(arg('count', '1')),
  intervalMs: Number(arg('interval-ms', '1000')),
  firstDelayMs: Number(arg('first-delay-ms', '3000')),
  message: arg('message', 'remote-chat'),
  prefix: arg('prefix', 'remote'),
};

const client = bedrock.createClient({
  host: options.host,
  port: options.port,
  username: options.username,
  offline: true,
  version: options.version,
});

const log = (event, data) =>
  console.log(JSON.stringify({ time: new Date().toISOString(), event, username: options.username, ...data }));

client.on('spawn', () => {
  log('spawn', { host: options.host, port: options.port });
  let sent = 0;
  const timer = setInterval(() => {
    if (sent >= options.count) {
      clearInterval(timer);
      log('sent', { count: sent, message: options.message });
      setTimeout(() => client.disconnect('bot test complete'), 1000);
      return;
    }
    sent += 1;
    const text = options.count === 1 ? options.message : `${options.prefix}-${String(sent).padStart(3, '0')}`;
    client.queue('text', {
      needs_translation: false,
      category: 'authored',
      type: 'chat',
      source_name: options.username,
      message: text,
      xuid: '',
      platform_chat_id: '',
      has_filtered_message: false,
    });
    log('send', { index: sent, message: text });
  }, options.count === 1 ? options.firstDelayMs : options.intervalMs);
});

client.on('text', (packet) => {
  log('text', {
    type: packet.type,
    source_name: packet.source_name,
    message: packet.message,
  });
});

client.on('error', (error) => {
  log('error', { message: String(error && error.stack ? error.stack : error) });
  process.exitCode = 1;
});

client.on('disconnect', (packet) => {
  log('disconnect', { reason: packet && packet.reason ? String(packet.reason) : JSON.stringify(packet) });
});

client.on('close', () => {
  log('close', {});
  setTimeout(() => process.exit(process.exitCode || 0), 100);
});

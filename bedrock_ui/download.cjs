// Download once per release/platform; subsequent builds use the verified local cache.
const fs = require('node:fs');
const path = require('node:path');
const os = require('node:os');
const crypto = require('node:crypto');
const release = require('./compiler-release.json');
module.exports = async function compilerDownload() {
  if (process.arch !== 'x64' || !['linux', 'win32'].includes(process.platform))
    throw new Error('Automatic compiler downloads support Linux and Windows x64. Set settings.compiler for another platform.');
  const name = `bedrock-ui-compiler-${process.platform === 'win32' ? 'windows' : 'linux'}-x64${process.platform === 'win32' ? '.exe' : ''}`;
  const directory = path.join(os.homedir(), '.cache', 'bedrock-ui-compiler', release.tag);
  const file = path.join(directory, name);
  const checksum = file + '.sha256';
  if (fs.existsSync(file) && fs.existsSync(checksum)) {
    const actual = crypto.createHash('sha256').update(fs.readFileSync(file)).digest('hex');
    if (actual === fs.readFileSync(checksum, 'utf8').trim()) return file;
  }
  const base = `https://github.com/${release.repository}/releases/download/${release.tag}/`;
  async function get(asset) {
    const response = await fetch(base + asset, { signal: AbortSignal.timeout(120000) });
    if (!response.ok) throw new Error(`Compiler download failed (${response.status}): ${asset}`);
    return Buffer.from(await response.arrayBuffer());
  }
  const sums = (await get('SHA256SUMS')).toString('utf8');
  const entry = sums.split('\n').find(line => line.trim().split(/\s+/)[1] === name);
  if (!entry) throw new Error(`Missing release checksum for ${name}`);
  const expected = entry.split(/\s+/)[0];
  const bytes = await get(name);
  if (crypto.createHash('sha256').update(bytes).digest('hex') !== expected)
    throw new Error('Downloaded compiler checksum mismatch');
  fs.mkdirSync(directory, { recursive: true });
  const temporary = file + '.' + process.pid + '.tmp';
  fs.writeFileSync(temporary, bytes, { mode: 0o755 });
  fs.renameSync(temporary, file);
  fs.writeFileSync(checksum, expected);
  return file;
};

// Download once per release/platform; subsequent builds use the verified local cache.
const fs = require('node:fs');
const path = require('node:path');
const os = require('node:os');
const crypto = require('node:crypto');
const { execFileSync } = require('node:child_process');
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
  function get(asset) {
    try {
      return execFileSync('gh', ['release', 'download', release.tag, '--repo', release.repository,
        '--pattern', asset, '--output', '-'], { maxBuffer: 64 * 1024 * 1024, timeout: 120000,
        stdio: ['ignore', 'pipe', 'pipe'] });
    } catch {
      throw new Error(`Could not download ${asset} with gh. Install GitHub CLI, run gh auth login, and ensure access to ${release.repository}.`);
    }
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

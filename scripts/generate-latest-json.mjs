#!/usr/bin/env node
// Writes the latest.json that `farview update` reads, for Linux packages you built
// yourself and put on your own HTTPS server next to it. Farview has no update server.
//
//   node scripts/generate-latest-json.mjs --version 2.5.1 --dir dist \
//     --base-url https://files.example.com/farview
import { createHash } from 'node:crypto';
import { readFileSync, readdirSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { parseArgs } from 'node:util';

const { values } = parseArgs({
  options: {
    version: { type: 'string' },
    dir: { type: 'string' },
    'base-url': { type: 'string' },
    notes: { type: 'string' },
    output: { type: 'string' },
  },
});
const version = (values.version || '').replace(/^v/, '');
const dir = values.dir;
const base = (values['base-url'] || '').replace(/\/+$/, '');
if (!/^\d+\.\d+\.\d+$/.test(version) || !dir || !base.startsWith('https://')) {
  console.error('Usage: generate-latest-json.mjs --version X.Y.Z --dir DIR --base-url https://... [--notes TEXT] [--output FILE]');
  process.exit(2);
}

const packages = {
  'linux-deb-amd64': `farview_${version}_amd64.deb`,
  'linux-deb-arm64': `farview_${version}_arm64.deb`,
  'linux-arch-x86_64': `farview-${version}-1-x86_64.pkg.tar.zst`,
};
const present = new Set(readdirSync(dir));
const platforms = {};
for (const [platform, file] of Object.entries(packages)) {
  if (!present.has(file)) continue;
  const sha256 = createHash('sha256').update(readFileSync(join(dir, file))).digest('hex');
  platforms[platform] = { version, url: `${base}/${file}`, sha256 };
}
if (!Object.keys(platforms).length) {
  console.error(`No Farview ${version} package found in ${dir}`);
  process.exit(1);
}

const output = values.output || join(dir, 'latest.json');
writeFileSync(output, JSON.stringify({ version, notes: values.notes || `Farview ${version}`, platforms }, null, 2) + '\n');
console.log(`Wrote ${output}: ${Object.keys(platforms).join(', ')}`);

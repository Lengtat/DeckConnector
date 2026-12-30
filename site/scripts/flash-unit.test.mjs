// node --test scripts/flash-unit.test.mjs
import assert from 'node:assert/strict'
import { createHash, randomBytes } from 'node:crypto'
import { test } from 'node:test'
import * as im from '../components/flash/improv.ts'
import { md5 } from '../components/flash/md5.ts'
import { isManifest, selectVariant } from '../components/flash/firmware.ts'

const hex = (s) => Uint8Array.from(s.split(' '), (x) => parseInt(x, 16))
const enc = (s) => new TextEncoder().encode(s)
const cat = (...a) => Uint8Array.from(a.flatMap((x) => [...x]))
const result = (cmd, ...strings) => {
  const body = strings.flatMap((s) => [enc(s).length, ...enc(s)])
  return im.frame(im.RESULT, Uint8Array.from([cmd, body.length, ...body]))
}

test('frames match IMPROV.md', () => {
  assert.deepEqual(im.rpc(im.CURRENT_STATE), hex('49 4D 50 52 4F 56 01 03 02 02 00 E5 0A'))
  assert.deepEqual(new im.Reader().feed(hex('0A 49 4D 50 52 4F 56 01 01 01 02 E2 0A')), [
    { type: im.STATE, data: hex('02') },
  ])
})

test('rpc refuses what the firmware refuses', () => {
  assert.throws(() => im.rpc(im.WIFI, 'a\0b', 'x'))
  assert.throws(() => im.rpc(im.WIFI, 'x'.repeat(256)))
  assert.deepEqual(im.strings(im.rpc(im.WIFI, 'Zuhause', 'pässwort').slice(11, -2)), ['Zuhause', 'pässwort'])
})

test('packets among log lines, fed one byte at a time', () => {
  const lines = []
  const r = new im.Reader((l) => lines.push(l))
  const stream = cat(
    enc('I (312) boot: ESP-IDF v6.0\r\nI (400) web: web login: admin / Secret123\n'),
    im.frame(im.STATE, hex('02')),
    enc('W (500) wifi: half a li'),
    im.frame(im.ERROR, hex('03')),
    enc('ne\nIMPRO not a frame\n'),
    result(im.INFO, 'Deck Connector', 'v1', 'ESP32-P4', 'deck-1'),
  )
  const got = []
  for (const b of stream) got.push(...r.feed(Uint8Array.of(b)))
  assert.deepEqual(
    got.map((p) => p.type),
    [im.STATE, im.ERROR, im.RESULT],
  )
  assert.deepEqual(im.strings(got[2].data.subarray(2)), ['Deck Connector', 'v1', 'ESP32-P4', 'deck-1'])
  assert.ok(lines.includes('I (400) web: web login: admin / ******'), lines.join('|'))
  assert.ok(!lines.join('\n').includes('Secret123'))
  assert.ok(lines.includes('W (500) wifi: half a li') && lines.includes('ne'), lines.join('|'))
  assert.ok(lines.includes('IMPRO not a frame'))
})

test('a bad checksum is dropped, the next frame still parses', () => {
  const bad = im.frame(im.STATE, hex('04'))
  bad[bad.length - 2] ^= 1
  const got = new im.Reader().feed(cat(bad, im.frame(im.STATE, hex('02'))))
  assert.deepEqual(got, [{ type: im.STATE, data: hex('02') }])
})

test('a frame cut short does not swallow the next one', () => {
  const real = im.frame(im.STATE, hex('02'))
  const long = result(im.INFO, 'Deck Connector', 'v0.2.0', 'ESP32-P4', 'deck-a')
  for (const head of [real.subarray(0, 9), long.subarray(0, 9), enc('IMPROV')])
    assert.deepEqual(new im.Reader().feed(cat(head, real)), [{ type: im.STATE, data: hex('02') }], String(head))
})

test('a lost port rejects at once and leaves no timeout behind', async () => {
  const late = []
  const onLate = (e) => late.push(e)
  process.on('unhandledRejection', onLate)
  const client = new im.Improv(() => Promise.reject(new Error('port closed')))
  await assert.rejects(client.state(50), /port closed/)
  await new Promise((r) => setTimeout(r, 100))
  process.off('unhandledRejection', onLate)
  assert.deepEqual(late, [])
})

/** An Improv client wired to a scripted bridge: `answer(cmd, data)` returns the bytes the bridge sends back. */
function rig(answer) {
  const sent = []
  const client = new im.Improv(async (b) => {
    const [p] = new im.Reader().feed(b)
    const cmd = p.data[0]
    sent.push([cmd, im.strings(p.data.subarray(2))])
    const out = answer(cmd, im.strings(p.data.subarray(2)), sent.length)
    if (out) setTimeout(() => client.feed(out), 5)
  })
  return { client, sent }
}

test('state, info, network and scan', async () => {
  const { client } = rig((cmd) => {
    if (cmd === im.CURRENT_STATE)
      return cat(im.frame(im.STATE, hex('04')), enc('log\n'), result(im.CURRENT_STATE, 'http://10.0.0.5'))
    if (cmd === im.INFO) return result(im.INFO, 'Deck Connector', 'v0.2.0', 'ESP32-P4', 'deck-a')
    if (cmd === im.NETWORK) return result(im.NETWORK, '7', 'http://10.0.0.5', 'http://10.0.0.9')
    if (cmd === im.SCAN)
      return cat(
        result(im.SCAN, 'Home', '-48', 'YES'),
        result(im.SCAN, 'Guest', '-70', 'NO'),
        result(im.SCAN, 'Home', '-80', 'YES'),
        result(im.SCAN),
      )
  })
  assert.deepEqual(await client.state(), { state: 4, url: 'http://10.0.0.5' })
  assert.equal((await client.info()).name, 'deck-a')
  assert.deepEqual(await client.network(), {
    online: true,
    wlan: true,
    lan: true,
    noWifi: false,
    urls: ['http://10.0.0.5', 'http://10.0.0.9'],
  })
  assert.deepEqual(await client.scan(), [
    { ssid: 'Home', rssi: -48, secured: true },
    { ssid: 'Guest', rssi: -70, secured: false },
  ])
})

test('errors reject with their code, a fresh command still works', async () => {
  const { client } = rig((cmd) =>
    cmd === im.WIFI
      ? cat(im.frame(im.STATE, hex('03')), im.frame(im.ERROR, hex('03')), im.frame(im.STATE, hex('02')))
      : result(im.INFO, 'Deck Connector'),
  )
  await assert.rejects(client.wifi('Home', 'wrongpass'), (e) => e instanceof im.ImprovError && e.code === 3)
  assert.equal((await client.info()).product, 'Deck Connector')
})

test('setup answers', async () => {
  const replies = [['ok'], ['restart'], ['error', 'admin_pass: 6 to 23 characters']]
  const { client, sent } = rig((cmd, _s, n) => result(cmd, ...replies[n - 1]))
  assert.deepEqual(await client.setup('', '', true), { ok: true, restart: false })
  assert.deepEqual(await client.setup('new-pass', 'deck-b', false), { ok: true, restart: true })
  assert.deepEqual(await client.setup('abc', '', false), { ok: false, message: 'admin_pass: 6 to 23 characters' })
  assert.deepEqual(sent[0], [im.SETUP, ['', '', '1']])
  assert.deepEqual(sent[1], [im.SETUP, ['new-pass', 'deck-b', '']])
})

test('waitReady polls until the booting bridge answers', async () => {
  const { client, sent } = rig((cmd, _s, n) => (n >= 3 ? im.frame(im.STATE, hex('02')) : null))
  const t0 = Date.now()
  assert.deepEqual(await client.waitReady(5000), { state: 2, url: undefined })
  assert.equal(sent.length, 3)
  assert.ok(Date.now() - t0 >= 1900)
})

test('waitReady gives up', async () => {
  const { client } = rig(() => null)
  await assert.rejects(client.waitReady(1500), (e) => e instanceof im.ImprovError && e.code === -1)
})

test('md5 matches node', () => {
  for (const n of [0, 1, 55, 56, 63, 64, 65, 1000, 100000]) {
    const b = randomBytes(n)
    assert.equal(md5(new Uint8Array(b)), createHash('md5').update(b).digest('hex'), `length ${n}`)
  }
})

test('every fix link in the flasher has its heading on the troubleshooting page', async () => {
  const { readFileSync } = await import('node:fs')
  const src = ['Flasher.tsx', 'Setup.tsx']
    .map((f) => readFileSync(new URL(`../components/flash/${f}`, import.meta.url), 'utf8'))
    .join('\n')
  const ids = [
    'browser',
    'https',
    'no-port',
    'driver',
    'port-busy',
    'no-answer',
    'wrong-chip',
    'chip-revision',
    'flash-stopped',
    'read-back',
    'firmware-download',
    'setup-no-answer',
    'wifi-join',
    'find-board',
  ]
  for (const id of ids)
    assert.ok(
      src.includes(`'${id}'`) || src.includes(`"${id}"`) || src.includes(`#${id}\``),
      `the flasher links #${id}`,
    )
  for (const page of ['flash-troubleshooting.mdx', 'flash-troubleshooting.de.mdx']) {
    const md = readFileSync(new URL(`../content/docs/${page}`, import.meta.url), 'utf8')
    for (const id of ids) assert.match(md, new RegExp(`^#+ .*\\[#${id}\\]$`, 'm'), `${page} has #${id}`)
  }
})

test('a picked manifest must have what the page reads', () => {
  const part = { path: 'deckconnector-factory.bin', offset: 0, size: 1861024 }
  const m = {
    version: 'v0.2.0',
    chip_id: 18,
    chip_revision: { min: 301, max: 399 },
    esptool: { baud: 921600 },
    console: { baud: 115200, improv: true },
    builds: {
      factory: { erase_all: true, parts: [part] },
      update: { erase_all: false, parts: [{ ...part, offset: 0x20000 }] },
    },
  }
  assert.ok(isManifest(m))
  const rev1Part = { path: 'deckconnector-rev1-factory.bin', offset: 0, size: 1861024 }
  const multi = {
    ...m,
    variants: [
      { chip_revision: { min: 301, max: 399 }, builds: m.builds },
      { chip_revision: { min: 1, max: 199 }, builds: { factory: { erase_all: true, parts: [rev1Part] } } },
    ],
  }
  assert.ok(isManifest(multi))
  assert.equal(selectVariant(multi, 301)?.builds.factory.parts[0].path, 'deckconnector-factory.bin')
  assert.equal(selectVariant(multi, 103)?.builds.factory.parts[0].path, 'deckconnector-rev1-factory.bin')
  assert.equal(selectVariant(multi, 250), null)
  for (const bad of [
    ...[
      { ...m, variants: [] },
      { ...m, variants: [{ chip_revision: { min: 1, max: 199 } }] },
    ],
    null,
    [],
    {
      name: 'ESP Web Tools',
      version: '1',
      builds: [{ chipFamily: 'ESP32-P4', parts: [{ path: 'a.bin', offset: 0 }] }],
    },
    { ...m, version: 3 },
    { ...m, chip_revision: undefined },
    { ...m, builds: { factory: { erase_all: true, parts: [] } } },
    { ...m, builds: { factory: { erase_all: true, parts: [{ ...part, offset: -4096 }] } } },
    { ...m, builds: { factory: { erase_all: true, parts: [{ ...part, offset: 0x10 }] } } },
    { ...m, builds: { factory: { erase_all: true, parts: [{ ...part, size: '1' }] } } },
    { ...m, builds: { ...m.builds, update: { parts: [{ path: 'x.bin' }] } } },
    { ...m, chip_id: '18' },
    { ...m, esptool: {} },
    { ...m, console: { improv: true } },
    { ...m, built: 1 },
    { ...m, builds: { factory: { erase_all: true, parts: [{ ...part, path: undefined }] } } },
    { ...m, builds: { factory: { erase_all: true, parts: [{ ...part, sha256: 1 }] } } },
    { ...m, builds: { factory: { erase_all: true, parts: [{ ...part, size: 0 }] } } },
  ])
    assert.equal(isManifest(bad), false, JSON.stringify(bad)?.slice(0, 80))
})

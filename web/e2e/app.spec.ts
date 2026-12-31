import type { WebSocketRoute } from '@playwright/test'
import { expect, login, sim, test } from './fixtures.ts'

const TABS = ['Overview', 'Sources', 'Deck', 'Network', 'Access', 'Firmware', 'Log', 'Diagnostics']

async function openTab(page: import('@playwright/test').Page, name: string) {
  await page.locator('.side:visible, .tabbar:visible').first().waitFor() // after a reload the shell comes late
  if (await page.locator('.side').isVisible()) await page.getByRole('tab', { name: new RegExp(`^${name}`) }).click()
  else if (['Overview', 'Sources', 'Network'].includes(name))
    await page
      .locator('.tabbar')
      .getByRole('button', { name: new RegExp(name) })
      .click()
  else {
    await page.locator('.tabbar').getByRole('button', { name: /More/ }).click()
    await page.getByRole('dialog').getByRole('button', { name, exact: true }).click()
  }
}

test('every tab renders in both languages and themes', async ({ app: page }) => {
  for (const name of TABS) {
    await openTab(page, name)
    await expect(page.locator('#tabpanel > .stack:not([hidden])').first()).toBeVisible()
  }
  await page.evaluate(() => {
    localStorage.setItem('dc.lang', '"de"')
    localStorage.setItem('dc.theme', '"light"')
  })
  await page.reload()
  await expect(page.locator('html')).toHaveAttribute('lang', 'de')
  await expect(page.locator('html')).toHaveAttribute('data-theme', 'light')
  await expect(page.getByText('Übersicht').filter({ visible: true }).first()).toBeVisible()
})

test('a setting goes into the save bar and can be discarded or saved', async ({ app: page }) => {
  await openTab(page, 'Deck')
  await page.getByRole('radio', { name: /Two keys/ }).click()
  const bar = page.getByRole('region', { name: 'Unsaved changes' })
  await expect(bar).toBeVisible()
  await openTab(page, 'Network')
  await expect(bar).toBeVisible()
  await bar.getByRole('button', { name: 'Discard' }).click()
  await expect(bar).toHaveCount(0)
  await openTab(page, 'Deck')
  await page.getByRole('radio', { name: /Two keys/ }).click()
  await bar.getByRole('button', { name: /^Save/ }).click()
  await expect(bar).toHaveCount(0)
  expect(await sim('GET', '/api/config')).toMatchObject({ menu_chord: 'keys' })
})

test('drafts from two tabs save in one request with only the changed fields', async ({ app: page }) => {
  const puts: unknown[] = []
  page.on('request', (r) => r.method() === 'PUT' && r.url().endsWith('/api/config') && puts.push(r.postDataJSON()))
  await page.route('**/api/config', async (r) => {
    if (r.request().method() === 'PUT') await new Promise((f) => setTimeout(f, 400))
    await r.fallback()
  })
  await openTab(page, 'Deck')
  await page.locator('#hold').fill('3')
  // Another client changes the brightness while this draft is open; the save must not set it back.
  await sim('PUT', '/api/config', { brightness: 55 })
  await openTab(page, 'Access')
  await page.locator('#cors-fold summary').click()
  await page.locator('#cors').fill('http://studio.local')
  const bar = page.getByRole('region', { name: 'Unsaved changes' })
  await bar.getByRole('button', { name: /^Save/ }).dblclick()
  await expect(bar).toHaveCount(0)
  expect(puts).toEqual([{ menu_hold_ms: 3000, cors_origins: 'http://studio.local' }])
  expect(await sim('GET', '/api/config')).toMatchObject({ brightness: 55, menu_hold_ms: 3000 })
})

test('the screen saver can dim instead of turning the screen off', async ({ app: page }) => {
  await sim('PUT', '/api/config', { screen_off_s: 0, screen_dim: 0 })
  await openTab(page, 'Deck')
  await expect(page.locator('#screen-dim')).toHaveCount(0)
  const saver = page.getByRole('combobox', { name: 'Screen saver after' })
  await saver.focus()
  await page.keyboard.press('ArrowDown')
  await expect(page.getByRole('listbox')).toBeVisible()
  await page.keyboard.press('ArrowDown')
  await page.keyboard.press('ArrowDown')
  await page.keyboard.press('Enter')
  await expect(page.getByRole('listbox')).toBeHidden()
  await expect(saver).toHaveText('5 min')
  await saver.click()
  await page.getByRole('option', { name: '15 min' }).click()
  await expect(saver).toHaveText('15 min')
  await page.locator('#screen-dim').getByRole('radio', { name: '30 %' }).click()
  await page.getByRole('region', { name: 'Unsaved changes' }).getByRole('button', { name: /^Save/ }).click()
  await expect.poll(() => sim('GET', '/api/config')).toMatchObject({ screen_off_s: 900, screen_dim: 30 })
  await sim('PUT', '/api/config', { screen_off_s: 0, screen_dim: 0 })
})

test('closing the Companion dialog while it tests the address saves nothing', async ({ app: page }) => {
  const puts: unknown[] = []
  page.on('request', (r) => r.method() === 'PUT' && r.url().endsWith('/api/config') && puts.push(r.postDataJSON()))
  await page.route('**/api/sources/probe', async (r) => {
    await new Promise((f) => setTimeout(f, 1500))
    await r.fulfill({ json: { ok: true } })
  })
  await openTab(page, 'Sources')
  await page.locator('#src-add').click()
  await page.locator('#m-sat').fill('10.9.9.9')
  await page.getByRole('dialog').getByRole('button', { name: /^Save/ }).click()
  await page.keyboard.press('Escape')
  await expect(page.getByRole('dialog')).toHaveCount(0)
  await page.waitForTimeout(2500)
  expect(puts).toEqual([])
})

test('a sloppy Companion address finds Companion on its port, and a miss says why and what was tried', async ({
  app: page,
}) => {
  const tried: string[] = []
  const answers: Record<string, object> = {
    'ws://10.9.9.9:8000': { ok: false, code: 'probe_not_ws', error: 'not a WebSocket' },
    'wss://10.9.9.9:8000': { ok: false, code: 'probe_tls', error: 'TLS failed' },
    'ws://10.9.9.9:8000/satellite': { ok: false, code: 'probe_not_ws', error: 'not a WebSocket' },
    '10.9.9.9': { ok: false, code: 'probe_refused', error: 'connection refused' },
    'ws://10.9.9.9:16623': { ok: true, version: '5.2.0' },
  }
  await page.route('**/api/sources/probe', async (r) => {
    const addr = (r.request().postDataJSON() as { addr: string }).addr
    tried.push(addr)
    await r.fulfill({ json: answers[addr] ?? { ok: false, code: 'probe_no_name', error: 'name not found' } })
  })
  await openTab(page, 'Sources')
  await page.locator('#src-add').click()
  await page.locator('#m-sat').fill('http://10.9.9.9:8000')
  await page.getByRole('dialog').getByRole('button', { name: /^Save/ }).click()
  await expect(page.getByText('Found Companion 5.2.0 at ws://10.9.9.9:16623.')).toBeVisible()
  expect(tried).toEqual(Object.keys(answers))
  expect(await sim('GET', '/api/config')).toMatchObject({ satellite: 'ws://10.9.9.9:16623' })
  await sim('PUT', '/api/config', { satellite: '' })

  tried.length = 0
  await page.locator('#src-add').click()
  await page.locator('#m-sat').fill('nobody.invalid')
  await page.getByRole('dialog').getByRole('button', { name: /^Save/ }).click()
  await expect(page.getByText('This name is not known in the network.')).toBeVisible()
  await expect(page.getByText('Tried nobody.invalid.')).toBeVisible()
  expect(tried).toEqual(['nobody.invalid'])
})

test('broken replies show a worded error and leave the rest of the page working', async ({ app: page, errors }) => {
  await page.route('**/api/tokens', (r) => r.fulfill({ json: null }))
  await page.route('**/api/config', (r) =>
    r.request().method() === 'PUT'
      ? r.fulfill({ status: 500, contentType: 'text/html', body: '<html><body><h1>500</h1></body></html>' })
      : r.fallback(),
  )
  await openTab(page, 'Access')
  await expect(page.getByText('The list of API keys could not be loaded.')).toBeVisible()
  await openTab(page, 'Deck')
  await page.getByRole('radio', { name: /Two keys/ }).click()
  await page.getByRole('region', { name: 'Unsaved changes' }).getByRole('button', { name: /^Save/ }).click()
  await expect(page.getByText('The connector answered with an error (500). Try again.')).toBeVisible()
  await expect(page.getByText('<html>')).toHaveCount(0)
  await openTab(page, 'Overview')
  await expect(page.locator('#bri-ov')).toBeVisible()
  errors.splice(0, errors.length, ...errors.filter((e) => !e.includes('status of 500')))
})

test('a dialog closed with Escape gives focus back to the button that opened it', async ({ app: page }) => {
  const btn = page.getByRole('button', { name: /Restart/ }).first()
  await btn.focus()
  await page.keyboard.press('Enter')
  await expect(page.getByRole('alertdialog')).toBeVisible()
  await page.keyboard.press('Escape')
  await expect(page.getByRole('alertdialog')).toHaveCount(0)
  await expect(btn).toBeFocused()
})

test('the menu chord cards are one tab stop and arrow keys move the choice', async ({ app: page }) => {
  await openTab(page, 'Deck')
  const auto = page.locator('#chord').getByRole('radio', { name: /Automatic/ })
  await auto.focus()
  await page.keyboard.press('ArrowRight')
  const keys = page.locator('#chord').getByRole('radio', { name: /Two keys/ })
  await expect(keys).toBeFocused()
  await expect(keys).toHaveAttribute('aria-checked', 'true')
  await expect(auto).toHaveAttribute('tabindex', '-1')
})

test('dialogs confirm, cancel and create', async ({ app: page }) => {
  await page
    .getByRole('button', { name: /Restart/ })
    .first()
    .click()
  const dlg = page.getByRole('alertdialog')
  await expect(dlg).toContainText('Restart the connector?')
  await dlg.getByRole('button', { name: 'Cancel' }).click()
  await expect(dlg).toHaveCount(0)
  await openTab(page, 'Access')
  await page.locator('#tok-add').click()
  await page.locator('#tname').fill('e2e-token')
  await page.getByRole('button', { name: 'Create' }).click()
  await expect(page.locator('#tokval')).toBeVisible()
  await page.keyboard.press('Escape')
  await page.mouse.click(5, 5)
  await expect(page.locator('#tokval')).toBeVisible()
  await expect(page.getByRole('dialog').getByRole('button', { name: 'Close' })).toHaveCount(0)
  await page.getByRole('button', { name: 'Done' }).click()
  await expect(page.getByText('e2e-token')).toBeVisible()
  await page.getByRole('button', { name: 'Delete: e2e-token' }).click()
  await page.getByRole('alertdialog').getByRole('button', { name: 'Delete' }).click()
  await expect(page.getByText('e2e-token')).toHaveCount(0)
})

test('connection rows form an accordion', async ({ app: page }) => {
  await openTab(page, 'Network')
  const lan = page.locator('#row-lan')
  const wlan = page.locator('#row-wlan')
  await lan.locator('summary').click()
  await expect(lan).toHaveAttribute('open', '')
  await wlan.locator('summary').click()
  await expect(wlan).toHaveAttribute('open', '')
  await expect(lan).not.toHaveAttribute('open', '')
})

test('the live deck is locked until remote control is on', async ({ app: page }) => {
  const sent: unknown[] = []
  page.on('request', (r) => r.method() === 'POST' && r.url().includes('/api/input') && sent.push(r.postDataJSON()))
  const toggle = page.locator('.deckToggle')
  if ((await toggle.isVisible()) && (await toggle.getAttribute('aria-expanded')) === 'false') await toggle.click()
  const key = page.getByRole('button', { name: 'Key 1, row 1' })
  // A locked key is aria-disabled but still clickable, as it is for a person.
  await key.click({ force: true })
  await expect(page.locator('#arm')).toHaveClass(/nudge/)
  expect(sent).toEqual([])
  await page.locator('#arm').click()
  await key.click({ force: true })
  await expect.poll(() => sent.length).toBeGreaterThan(0)
  expect(sent[0]).toMatchObject({ key: 0, to: 'app' })
})

test('the Wi-Fi list scans only once its row opens, also when a fixed address opens it', async ({ app: page }) => {
  let scans = 0
  page.on('request', (r) => r.url().includes('/api/wifi/scan') && scans++)
  await openTab(page, 'Network')
  await expect(page.locator('#row-wlan')).toBeVisible()
  expect(scans).toBe(0)
  await page.locator('#row-wlan summary').click()
  await expect.poll(() => scans).toBeGreaterThan(0)
  await page.route('**/api/config', async (r) => {
    if (r.request().method() !== 'GET') return r.fallback()
    const res = await r.fetch()
    const cfg = (await res.json()) as { wlan: object }
    await r.fulfill({
      response: res,
      json: { ...cfg, wlan: { ...cfg.wlan, dhcp: false, ip: '10.0.0.5', mask: '255.255.255.0' } },
    })
  })
  await page.reload()
  await openTab(page, 'Network')
  await expect(page.locator('#row-wlan .wlist')).toBeVisible()
  await page.unrouteAll({ behavior: 'ignoreErrors' })
})

test('long lists scroll inside their own box', async ({ app: page }) => {
  await page.route('**/api/wifi/scan', (r) =>
    r.fulfill({
      json: Array.from({ length: 60 }, (_, i) => ({
        ssid: `Net-${i}`,
        bssid: `aa:bb:cc:00:00:${i.toString(16).padStart(2, '0')}`,
        rssi: -50 - (i % 40),
        channel: 1 + (i % 11),
        open: i % 5 === 0,
      })),
    }),
  )
  await openTab(page, 'Network')
  await page.locator('#row-wlan summary').click()
  const list = page.locator('.wlist')
  await expect(list.locator('.wgrp')).toHaveCount(60)
  const box = await list.evaluate((el) => ({ h: el.clientHeight, sh: el.scrollHeight }))
  expect(box.h).toBeLessThanOrEqual(420)
  expect(box.sh).toBeGreaterThan(box.h)
  await openTab(page, 'Log')
  await expect(page.locator('.lg-box')).toHaveCSS('overflow-y', 'auto')
  // the list fills the window instead of the page scrolling; a phone with a notice above may hit the 320 px floor
  if (test.info().project.name === 'phone') return
  await expect.poll(() => page.evaluate(() => document.documentElement.scrollHeight - innerHeight)).toBe(0)
  expect(await page.locator('.lg-box').evaluate((el) => el.clientHeight)).toBeGreaterThan(320)
})

test('a pairing answer names the host that asked', async ({ app: page }) => {
  const docks: unknown[] = []
  await page.route('**/api/status', async (r) => {
    const res = await r.fetch()
    const j = (await res.json()) as Record<string, unknown>
    j.pairing = {
      request: '192.168.1.50',
      request_name: 'studio-pc',
      hosts: [],
      denied: [{ ip: '10.0.0.9', since_s: 0 }],
    }
    await r.fulfill({ response: res, json: j })
  })
  await page.route('**/api/dock', (r) => (docks.push(r.request().postDataJSON()), r.fulfill({ json: { ok: true } })))
  await page.reload()
  await page.locator('#ntc-pair').getByRole('button', { name: 'Accept' }).first().click()
  await expect.poll(() => docks).toEqual([{ accept: true, ip: '192.168.1.50' }])
  await page.unrouteAll({ behavior: 'ignoreErrors' })
})

test('a notice opens the log on its kind, with the newest matching entry open', async ({ app: page }) => {
  await page.route('**/api/status', async (r) => {
    const res = await r.fetch()
    const j = (await res.json()) as Record<string, unknown>
    j.pairing = { request: '192.168.1.50', request_name: 'studio-pc', hosts: [], denied: [] }
    await r.fulfill({ response: res, json: j })
  })
  const ask = { ...FAKE[0], seq: 251, kind: 'pairing', code: 'pair_asks', level: 'warn', args: ['192.168.1.50'] }
  await page.route(
    (u) => u.pathname === '/api/events',
    (r) =>
      r.fulfill({ json: { events: [ask, ...FAKE.slice(0, 20)], oldest: 1, newest: 251, total: 251, store: 'flash' } }),
  )
  await page.reload()
  await openTab(page, 'Log')
  await page.locator('#lg-q').fill('nothing like this')
  await openTab(page, 'Overview')
  await page.locator('#ntc-pair').getByRole('button', { name: 'Show in log' }).click()
  await expect(page.locator('#lg-q')).toHaveValue('')
  await expect(
    page.locator('.lg-row').filter({ hasText: '192.168.1.50 asks to pair' }).getByRole('button'),
  ).toHaveAttribute('aria-expanded', 'true')
  await expect(page.locator('.lg-box')).not.toContainText('Companion connected')
  await page.unrouteAll({ behavior: 'ignoreErrors' })
})

test.describe(() => {
  test.use({ timezoneId: 'America/New_York' })
  test('a 12-hour time in the log stays on one line', async ({ app: page }) => {
    await page.route(
      (u) => u.pathname === '/api/events',
      (r) => r.fulfill({ json: { events: FAKE.slice(0, 5), oldest: 1, newest: 250, total: 250, store: 'flash' } }),
    )
    await page.reload()
    await openTab(page, 'Log')
    const time = page.locator('.lg-row time').first()
    await expect(time).toHaveText(/\d (AM|PM)$/)
    const lines = await time.evaluate((el) => {
      const r = document.createRange()
      r.selectNodeContents(el)
      return new Set([...r.getClientRects()].map((x) => Math.round(x.top))).size
    })
    expect(lines).toBe(1)
    await page.unrouteAll({ behavior: 'ignoreErrors' })
  })
})

test('a restart shows the addresses the device names in its reply', async ({ app: page }) => {
  await page.route('**/api/config', (r) =>
    r.request().method() === 'PUT'
      ? r.fulfill({ json: { ok: true, restart: true, reach: ['http://192.168.1.77', 'http://studio.local'] } })
      : r.fallback(),
  )
  await openTab(page, 'Deck')
  await page.getByRole('radio', { name: /Full speed/ }).click()
  await page.getByRole('region', { name: 'Unsaved changes' }).getByRole('button', { name: /^Save/ }).click()
  await page.getByRole('alertdialog').getByRole('button', { name: 'Save and restart' }).click()
  await expect(page.getByRole('link', { name: 'http://studio.local' })).toBeVisible()
  await expect(page.getByRole('link', { name: 'http://192.168.1.77' })).toBeVisible()
})

test('the Log tab shows the device timeline with its restart', async ({ app: page }) => {
  await openTab(page, 'Log')
  await expect(page.locator('.lg-bootdiv').first()).toContainText('Restarted ')
})

// Events the firmware would page: 250 in all, a LAN warning in the newest page and the oldest one only on page 2.
const FAKE = Array.from({ length: 250 }, (_, i) => {
  const seq = 250 - i
  const lan = seq === 240
  const lost = seq >= 245 && seq <= 247 // the same thing three times: one row
  return {
    seq,
    at: Math.floor(Date.now() / 1000) - i * 60,
    since_s: 9999,
    boot: 0,
    kind: lan ? 'lan' : 'source',
    code: lan ? 'lan_dead' : lost ? 'companion_lost' : seq === 1 ? 'companion_setup' : 'companion_connected',
    level: lan || lost ? 'warn' : 'ok',
    args: lost ? ['closed'] : [`10.0.0.${seq % 250}:16622`, 'LAN'],
    text: 'x',
  }
})

test('Log: problems, kinds, search and older pages on scrolling', async ({ app: page }) => {
  await page.route(
    (u) => u.pathname === '/api/events',
    (r) => {
      const q = new URL(r.request().url()).searchParams
      const before = Number(q.get('before')) || Infinity
      const events = FAKE.filter((e) => e.seq < before).slice(0, 200)
      return r.fulfill({ json: { events, oldest: 1, newest: 250, total: 250, store: 'flash' } })
    },
  )
  await openTab(page, 'Log')
  const box = page.locator('.lg-box')
  await expect(page.locator('.lg-foot')).toContainText('of 250 entries')
  await expect(box).toContainText('LAN dead')
  await page.getByRole('radio', { name: 'Problems' }).click()
  await expect(box.locator('.lg-row')).toHaveCount(2)
  await expect(box.locator('.lg-row').first()).toContainText('Companion lost: closed×3')
  await page.getByRole('radio', { name: 'All' }).click()
  if (await page.locator('.lg .chips').isVisible()) {
    await page.locator('.chip').filter({ hasText: 'Network' }).click()
    await expect(box).not.toContainText('LAN dead')
    await page.locator('.chip').filter({ hasText: 'Network' }).click()
  }
  await page.locator('#lg-q').fill('10.0.0.200')
  await expect(box.locator('.lg-row')).toHaveCount(1)
  await page.locator('#lg-q').fill('')
  await expect(box).not.toContainText('set up over Satellite')
  await box.evaluate((el) => el.scrollTo(0, el.scrollHeight))
  await expect(box).toContainText('set up over Satellite')
})

test('a new event arrives over the socket without a reload', async ({ app: page }) => {
  await page.routeWebSocket('**/api/ws', (ws) => {
    const server = ws.connectToServer()
    ws.onMessage((m) => server.send(m))
    server.onMessage((m) => ws.send(m))
    setTimeout(
      () =>
        ws.send(
          JSON.stringify({
            t: 'event',
            event: { ...FAKE[0], seq: 9000, code: 'pair_asks', kind: 'pairing', level: 'warn', args: ['10.9.9.9'] },
          }),
        ),
      1500,
    )
  })
  await page.reload()
  await expect(page.locator('#tabpanel')).toBeVisible()
  await openTab(page, 'Log')
  await expect(page.locator('.lg-box')).toContainText('10.9.9.9 asks to pair')
})

test('an event that arrives while the log loads stays in the list', async ({ app: page }) => {
  let sock: WebSocketRoute | undefined
  await page.routeWebSocket('**/api/ws', (ws) => {
    const server = ws.connectToServer()
    ws.onMessage((m) => server.send(m))
    server.onMessage((m) => ws.send(m))
    sock = ws
  })
  let release = () => {}
  const held = new Promise<void>((r) => (release = r))
  await page.route(
    (u) => u.pathname === '/api/events',
    async (r) => {
      await held
      const before = Number(new URL(r.request().url()).searchParams.get('before')) || Infinity
      const events = FAKE.filter((e) => e.seq < before).slice(0, 200)
      await r.fulfill({ json: { events, oldest: 1, newest: 250, total: 250, store: 'flash' } })
    },
  )
  await page.reload()
  await expect(page.locator('#tabpanel')).toBeVisible()
  const asked = page.waitForRequest((r) => new URL(r.url()).pathname === '/api/events')
  await openTab(page, 'Log')
  await asked
  const event = { ...FAKE[0], seq: 251, code: 'pair_asks', kind: 'pairing', level: 'warn', args: ['10.9.9.9'] }
  expect(sock).toBeDefined()
  sock?.send(JSON.stringify({ t: 'event', event }))
  await expect(page.locator('.lg-box')).toContainText('10.9.9.9 asks to pair') // taken before the list comes
  release()
  await expect(page.locator('.lg-foot')).toContainText('of 250 entries')
  await expect(page.locator('.lg-box')).toContainText('10.9.9.9 asks to pair')
  await page.unrouteAll({ behavior: 'ignoreErrors' })
})

test('logging out says so on the login page', async ({ app: page }) => {
  if (await page.locator('.side').isVisible()) await page.getByRole('button', { name: 'Log out' }).click()
  else {
    await page.locator('.tabbar').getByRole('button', { name: /More/ }).click()
    await page.getByRole('dialog').getByRole('button', { name: 'Log out' }).click()
  }
  await expect(page.getByText('You logged out.')).toBeVisible()
})

test('the plus on the overview opens the add dialog, and the certificate pin waits behind a link', async ({
  app: page,
}) => {
  await page.getByRole('button', { name: 'Add source' }).first().click()
  const dlg = page.getByRole('dialog')
  await expect(dlg).toBeVisible()
  await dlg.locator('#m-sat').fill('wss://companion.example/satellite')
  await expect(dlg.locator('#m-satpin')).toHaveCount(0)
  await dlg.getByRole('button', { name: 'Pin certificate' }).click()
  await expect(dlg.locator('#m-satpin')).toBeVisible()
})

test('saving a backup asks whether passwords go in', async ({ app: page }) => {
  await openTab(page, 'Firmware')
  await page.locator('#bak-dl').click()
  const dlg = page.getByRole('dialog')
  await expect(dlg.getByRole('radio', { name: /Settings only/ })).toHaveAttribute('aria-checked', 'true')
  await dlg.getByRole('radio', { name: /With passwords/ }).click()
  const [file] = await Promise.all([page.waitForEvent('download'), dlg.getByRole('button', { name: /^Save/ }).click()])
  expect(file.suggestedFilename()).toMatch(/-backup\.json$/)
})

test('a restore with HTTPS only on a device without HTTPS takes the rest and says why', async ({
  app: page,
  errors,
}) => {
  await openTab(page, 'Firmware')
  const cfg = (await sim('GET', '/api/config')) as Record<string, unknown>
  await page.locator('input[type=file][accept^="application/json"]').setInputFiles({
    name: 'backup.json',
    mimeType: 'application/json',
    buffer: Buffer.from(JSON.stringify({ ...cfg, https_only: true, brightness: 35 })),
  })
  await page.getByRole('alertdialog').getByRole('button', { name: 'Apply' }).click()
  await expect(page.getByText(/HTTPS is not running/)).toBeVisible()
  await expect(page.getByText('Settings applied')).toBeVisible()
  expect(await sim('GET', '/api/config')).toMatchObject({ https_only: false, brightness: 35 })
  errors.splice(0, errors.length, ...errors.filter((e) => !e.includes('status of 409')))
})

test('without the password, the login page shows it on the deck or asks the deck for a reset', async ({ page }) => {
  await sim('PUT', '/api/config', { setup_done: true })
  const calls: string[] = []
  await page.route('**/api/password/**', (r) => {
    calls.push(`${r.request().method()} ${new URL(r.request().url()).pathname}`)
    return r.fulfill({ json: { ok: true, s: 60 } })
  })
  await page.addInitScript(() => localStorage.setItem('dc.lang', '"en"'))
  await page.goto('/')
  await page.getByRole('button', { name: 'Password on the deck' }).click()
  await expect(page.getByRole('button', { name: /On the deck for/ })).toBeDisabled()
  await page.getByRole('button', { name: 'Reset…' }).click()
  await page.getByRole('alertdialog').getByRole('button', { name: 'Confirm on the deck' }).click()
  await expect(page.getByText(/Confirm on the deck\. \d+ s left/)).toBeVisible()
  await page.getByRole('button', { name: 'Cancel' }).click()
  expect(calls).toEqual(['POST /api/password/show', 'POST /api/password/reset', 'DELETE /api/password/reset'])
})

test('a question the deck turned down a moment ago says when to try again', async ({ page }) => {
  await sim('PUT', '/api/config', { setup_done: true })
  await page.route('**/api/password/show', (r) =>
    r.fulfill({ status: 429, json: { ok: false, error: 'paused', code: 'paused', retry: 42 } }),
  )
  await page.addInitScript(() => localStorage.setItem('dc.lang', '"en"'))
  await page.goto('/')
  await page.getByRole('button', { name: 'Password on the deck' }).click()
  await expect(page.getByText('Too soon after the last question on the deck. Try again in 42 s.')).toBeVisible()
})

test('the deck menu button closes the menu it opened', async ({ app: page }) => {
  const btn = page.locator('#card-ctl .btnrow3 button').first()
  await expect(btn).toHaveText('Deck menu')
  await btn.click()
  await expect(btn).toHaveText('Close menu')
  await expect(btn).toHaveAttribute('aria-pressed', 'true')
  await btn.click()
  await expect(btn).toHaveText('Deck menu')
})

test('the deck can let a browser in without the password', async ({ page }) => {
  await sim('PUT', '/api/config', { setup_done: true })
  // The simulator accepts every login request after a second (DB_SIM_LOGIN_ACCEPT).
  await page.addInitScript(() => localStorage.setItem('dc.lang', '"en"'))
  await page.goto('/')
  await page.getByRole('button', { name: 'Ask the deck' }).click()
  await expect(page.getByText(/Accept on the deck\. \d+ s left/)).toBeVisible()
  await expect(page.locator('#lpw')).toHaveCount(0, { timeout: 8000 })
  await expect(page.getByRole('heading', { name: 'Overview' }).first()).toBeAttached()
})

test('an error toast shows above an open dialog and can be read and used there', async ({ app: page, errors }) => {
  await openTab(page, 'Access')
  await page.route('**/api/tokens', (r) =>
    r.request().method() === 'POST'
      ? r.fulfill({ status: 500, json: { ok: false, error: 'flash full' } })
      : r.fallback(),
  )
  await page.locator('#tok-add').first().click()
  await page.locator('#tname').fill('e2e-toast')
  await page.getByRole('button', { name: 'Create' }).click()
  const alert = page.getByRole('alert').filter({ hasText: 'flash full' })
  await expect(alert).toBeVisible()
  await expect(page.getByRole('dialog')).toBeVisible()
  const onTop = await alert.evaluate((el) => {
    const r = el.getBoundingClientRect()
    return el.contains(document.elementFromPoint(r.x + r.width / 2, r.y + r.height / 2)) && !el.closest('[inert]')
  })
  expect(onTop).toBe(true)
  await page.screenshot({ path: 'test-results/toast-over-dialog.png' })
  errors.splice(0, errors.length, ...errors.filter((e) => !e.includes('500')))
})

test('settings that fail to load disable editing, say so, and load on a later try', async ({ page, errors }) => {
  await page.route('**/api/input**', (r) => r.fulfill({ json: { ok: true } }))
  await sim('PUT', '/api/setup', { step: 0 })
  await sim('PUT', '/api/config', { setup_done: true })
  let fail = 2
  await page.route('**/api/config', (r) =>
    r.request().method() === 'GET' && fail-- > 0 ? r.fulfill({ status: 503, json: { ok: false } }) : r.fallback(),
  )
  await page.addInitScript(() => localStorage.setItem('dc.lang', '"en"'))
  await page.goto('/#sources')
  await login(page)
  const notice = page.getByText('Settings could not be loaded.').first()
  await expect(notice).toBeVisible()
  await expect(page.locator('#src-add')).toBeDisabled()
  await expect(notice).toHaveCount(0, { timeout: 15_000 })
  await expect(page.locator('#src-add')).toBeEnabled()
  errors.splice(0, errors.length, ...errors.filter((e) => !e.includes('status of 503')))
})

test('a failed logout keeps the page and says the session may still be valid', async ({ app: page, errors }) => {
  await page.route('**/api/logout', (r) => r.fulfill({ status: 500, json: { ok: false, error: 'busy' } }))
  if (await page.locator('.side').isVisible()) await page.getByRole('button', { name: 'Log out' }).click()
  else {
    await page.locator('.tabbar').getByRole('button', { name: /More/ }).click()
    await page.getByRole('dialog').getByRole('button', { name: 'Log out' }).click()
  }
  await expect(page.getByRole('alert').filter({ hasText: 'may still be valid' })).toBeVisible()
  await expect(page.locator('#lpw')).toHaveCount(0)
  errors.splice(0, errors.length, ...errors.filter((e) => !e.includes('status of 500')))
})

test('a login the browser does not keep goes back to the login page and says why', async ({ page }) => {
  await sim('PUT', '/api/config', { setup_done: true })
  await page.addInitScript(() => localStorage.setItem('dc.lang', '"en"'))
  await page.goto('/')
  await page.route('**/api/status', (r) => r.fulfill({ status: 401, json: { ok: false, error: 'login required' } }))
  await page.locator('#lpw').fill('simulator-pass')
  await page.keyboard.press('Enter')
  await expect(page.getByText('The browser did not keep the login.')).toBeVisible()
  await expect(page.locator('#lpw')).toBeVisible()
  await expect(page.getByText('No deck attached')).toHaveCount(0)
})

test('a session that ends on a live page keeps the page and its draft behind the login bar', async ({ app: page }) => {
  await openTab(page, 'Deck')
  await page.locator('#hold').fill('3')
  await page.request.post('/api/logout', { headers: { 'X-DeckConnector': '1' } })
  const bar = page.getByRole('region', { name: 'Unsaved changes' })
  await page.evaluate(() => scrollTo(0, document.body.scrollHeight))
  await bar.getByRole('button', { name: /^Save/ }).click()
  await expect(page.locator('#lpw-bar')).toBeInViewport()
  expect((await page.locator('#lpw-bar').boundingBox())?.width).toBeGreaterThan(150)
  await page.locator('#lpw-bar').fill('simulator-pass')
  await page.keyboard.press('Enter')
  await expect(page.locator('#lpw-bar')).toHaveCount(0)
  await expect(page.locator('#hold')).toHaveValue('3')
  await bar.getByRole('button', { name: /^Save/ }).click()
  await expect.poll(() => sim('GET', '/api/config')).toMatchObject({ menu_hold_ms: 3000 })
})

test('a hold time left bad behind "Web only" does not fail the save', async ({ app: page }) => {
  await openTab(page, 'Deck')
  await page.locator('#hold').fill('0.2')
  await page.getByRole('radio', { name: /^Web only/ }).click()
  await page.getByRole('region', { name: 'Unsaved changes' }).getByRole('button', { name: /^Save/ }).click()
  await expect.poll(() => sim('GET', '/api/config')).toMatchObject({ menu_chord: 'off', menu_hold_ms: 2000 })
  await page
    .getByRole('radio', { name: /^Automatic/ })
    .last()
    .click()
  await page.locator('#hold').fill('0.2')
  await page.getByRole('radio', { name: /^Web only/ }).click()
  await expect(page.getByRole('region', { name: 'Unsaved changes' })).toHaveCount(0)
})

test('Access saves past a stored CORS list the page cannot read, and opens the fold on a bad edit', async ({
  app: page,
}) => {
  await sim('PUT', '/api/config', { cors_origins: '*' })
  await openTab(page, 'Access')
  const bar = page.getByRole('region', { name: 'Unsaved changes' })
  await page.locator('#proxy').fill('10.0.0.7')
  await bar.getByRole('button', { name: /^Save/ }).click()
  await expect.poll(() => sim('GET', '/api/config')).toMatchObject({ trusted_proxy: '10.0.0.7', cors_origins: '*' })
  await page.locator('#cors-fold summary').click()
  await page.locator('#cors').fill('not a url')
  await page.locator('#cors-fold summary').click()
  await bar.getByRole('button', { name: /^Save/ }).click()
  await expect(page.locator('#cors')).toBeFocused()
})

test('each click on a switch flips what it shows, also while a save runs', async ({ app: page }) => {
  const sent: unknown[] = []
  let reads = 0
  // slow answers: the reads after the two saves overlap, and only the later one may count
  await page.route('**/api/config', async (r) => {
    if (r.request().method() === 'PUT') {
      sent.push(r.request().postDataJSON())
      await new Promise((f) => setTimeout(f, 400))
      return r.fallback()
    }
    const res = await r.fetch()
    await new Promise((f) => setTimeout(f, 300))
    await r.fulfill({ response: res })
    reads++
  })
  await openTab(page, 'Access')
  const sw = page.locator('#qr-login')
  await expect(sw).toHaveAttribute('aria-checked', 'true')
  await sw.click()
  await sw.click()
  await expect(sw).toHaveAttribute('aria-checked', 'true')
  const after = reads
  await expect.poll(() => sent).toEqual([{ qr_login: false }, { qr_login: true }])
  await expect.poll(() => sim('GET', '/api/config')).toMatchObject({ qr_login: true })
  await expect.poll(() => reads).toBeGreaterThanOrEqual(after + 2)
  await page.waitForTimeout(500)
  expect(await sw.getAttribute('aria-checked')).toBe('true')
})

test('a slider saves once when its save is still running as the focus leaves', async ({ app: page }) => {
  const sent: unknown[] = []
  await sim('PUT', '/api/config', { speaker: true })
  await page.route('**/api/config', async (r) => {
    if (r.request().method() === 'PUT') {
      sent.push(r.request().postDataJSON())
      await new Promise((f) => setTimeout(f, 1000))
    }
    return r.fallback()
  })
  await page.reload()
  const vol = page.locator('#vol-ov')
  await expect(vol).toBeEnabled()
  await vol.focus()
  await page.keyboard.press('ArrowRight')
  await expect.poll(() => sent.length).toBe(1) // the key's save, 700 ms after the key
  await vol.blur()
  await expect.poll(() => sim('GET', '/api/config')).toMatchObject({ volume: 5 })
  await page.waitForTimeout(500)
  expect(sent).toEqual([{ volume: 5 }])
  await sim('PUT', '/api/config', { volume: 0 })
  await page.unrouteAll({ behavior: 'ignoreErrors' })
})

test('without a speaker every sound option is gone, and the Deck tab brings them back', async ({ app: page }) => {
  await expect(page.locator('#vol-ov')).toHaveCount(0)
  await expect(page.getByRole('button', { name: 'Find connector' })).toHaveCount(0)
  await openTab(page, 'Deck')
  const sw = page.locator('#speaker')
  await expect(sw).toHaveAttribute('aria-checked', 'false')
  await sw.click()
  await page.getByRole('region', { name: 'Unsaved changes' }).getByRole('button', { name: /^Save/ }).click()
  await expect.poll(() => sim('GET', '/api/config')).toMatchObject({ speaker: true })
  await openTab(page, 'Overview')
  await expect(page.locator('#vol-ov')).toBeVisible()
  await page.getByRole('button', { name: 'Find connector' }).click()
  await openTab(page, 'Deck')
  await sw.click()
  await page.getByRole('region', { name: 'Unsaved changes' }).getByRole('button', { name: /^Save/ }).click()
  await expect.poll(() => sim('GET', '/api/config')).toMatchObject({ speaker: false })
  await openTab(page, 'Overview')
  await expect(page.locator('#vol-ov')).toHaveCount(0)
})

test('a server URL pasted with spaces still offers the certificate pin', async ({ app: page }) => {
  await page.getByRole('button', { name: 'Add source' }).first().click()
  const dlg = page.getByRole('dialog')
  await dlg.getByRole('radio', { name: 'Custom server' }).click()
  await dlg.locator('#m-url').fill(' wss://studio.example:9443/deckconnector ')
  await expect(dlg.locator('#m-spin')).toBeVisible()
})

test('a stored Wi-Fi can be forgotten after a confirm', async ({ app: page }) => {
  let sent: unknown = null
  await page.route('**/api/config', async (r) => {
    if (r.request().method() === 'PUT') {
      sent = r.request().postDataJSON() as unknown
      return r.fulfill({ json: { ok: true, restart: true, reach: ['http://127.0.0.1'] } })
    }
    const res = await r.fetch()
    await r.fulfill({ response: res, json: { ...((await res.json()) as object), wifi_ssid: 'Nachbar' } })
  })
  await page.reload()
  await expect(page.locator('.side:visible, .tabbar:visible').first()).toBeVisible()
  await openTab(page, 'Network')
  await page.locator('#row-wlan').click()
  await page.getByRole('button', { name: 'Forget Wi-Fi' }).click()
  await expect(page.getByText('Forget Nachbar?')).toBeVisible()
  await expect(page.getByText('It then has no network.')).toBeVisible() // the simulator has no cable
  await page.getByRole('button', { name: 'Forget', exact: true }).click()
  await expect.poll(() => sent).toEqual({ wifi_ssid: '', wifi_pass: '', wifi_bssid: '' })
  await page.unrouteAll({ behavior: 'ignoreErrors' })
})

test('a login that fails for another reason than the password says why', async ({ page, errors }) => {
  await sim('PUT', '/api/setup', { step: 0 })
  await sim('PUT', '/api/config', { setup_done: true })
  await page.addInitScript(() => localStorage.setItem('dc.lang', '"en"'))
  await page.goto('/')
  await page.route('**/api/login', (r) => r.fulfill({ status: 500, json: { ok: false, error: 'flash busy' } }))
  await page.locator('#lpw').fill('anything')
  await page.keyboard.press('Enter')
  await expect(page.getByText('The connector refused it: flash busy')).toBeVisible()
  await expect(page.getByText('Wrong password.')).toHaveCount(0)
  await page.unroute('**/api/login')
  await page.locator('#lpw').fill('not-the-password')
  await page.keyboard.press('Enter')
  await expect(page.getByText('Wrong password.')).toBeVisible()
  errors.splice(0, errors.length, ...errors.filter((e) => !/status of (500|403)/.test(e)))
})

test('a status reply with an error is shown and does not count as offline', async ({ app: page, errors }) => {
  await page.route('**/api/status', (r) => r.fulfill({ status: 500, json: { ok: false, error: 'oops' } }))
  await page.evaluate(() => document.dispatchEvent(new Event('visibilitychange')))
  await expect(page.getByText('The status could not be read').first()).toBeVisible()
  await expect(page.getByText(/not reachable|Reconnecting/i)).toHaveCount(0)
  errors.splice(0, errors.length, ...errors.filter((e) => !e.includes('status of 500')))
})

test('Matter starts at once when turned on and asks for a restart when turned off', async ({ app: page }) => {
  await sim('POST', '/api/matter', { on: false })
  let restarts = 0
  await page.route('**/api/reboot', (r) => (restarts++, r.fulfill({ json: { ok: true } })))
  await openTab(page, 'Sources')
  const on = page.locator('#matter-on')
  // off waits for a restart, which the simulator never gets here: an earlier run may leave Matter running
  await expect(on).toHaveAttribute('aria-checked', 'false')
  await on.click()
  await expect(page.locator('#matter-code')).toContainText('34970112332')
  await expect(page.getByRole('img', { name: 'MT:-24J0AFN00KA0648G00' })).toBeVisible()
  expect(restarts).toBe(0)
  await on.click()
  const ask = page.getByRole('alertdialog')
  await expect(ask).toContainText('Turn off Matter?')
  await ask.getByRole('button', { name: 'Restart' }).click()
  await expect.poll(() => restarts).toBe(1)
  await expect.poll(() => sim('GET', '/api/status')).toMatchObject({ matter: { on: false } })
})

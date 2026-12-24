import {
  CircleAlert,
  EthernetPort,
  Network as NetIcon,
  Tag as TagIcon,
  Unplug,
  Wifi,
  WifiOff,
  WifiSync,
} from 'lucide-react'
import { useState } from 'react'
import { api } from '../api/client'
import type { IpConf } from '../api/types'
import { putConfig } from '../app/actions'
import { refreshConfig, refreshStatus } from '../app/connection'
import { reachList, sigWord } from '../app/derive'
import { wifiScanAtom } from '../app/state'
import { getState, useStore } from '../app/store'
import { useUi } from '../app/ui'
import { Card } from '../components/Card'
import { Btn, describedBy, Field, Seg, SIcon, Switch } from '../components/controls'
import { CopyField } from '../components/InputAction'
import { Row } from '../components/Row'
import { useDraft } from '../components/SaveBar'
import { WifiPicker, type WifiChoice } from '../components/WifiPicker'
import type { Key } from '../i18n/types'
import { ls } from '../lib/util'
import { ipErrors, NAME_RE, nameError, securedWifi, splitCidr, wifiError, type IpErrors } from '../lib/validate'

export const EMPTY: IpConf = { dhcp: true, ip: '', mask: '', gateway: '', dns: '' }
const LABEL: Record<'ip' | 'mask' | 'gateway' | 'dns', Key> = {
  ip: 'net.ip',
  mask: 'net.mask',
  gateway: 'net.gw',
  dns: 'net.dns',
}

export function NetBlock(p: { id: string; v: IpConf; set: (v: IpConf) => void; err: IpErrors; cur?: string }) {
  const { id, v, set, err } = p
  const { t } = useUi()
  return (
    <div className="stack" style={{ gap: 10 }}>
      <div className="field">
        <span className="flabel">{t('net.ipmode')}</span>
        <Seg
          id={`${id}-dhcp`}
          label={t('net.ipmode')}
          value={v.dhcp ? 'auto' : 'static'}
          onChange={(m) => set({ ...v, dhcp: m === 'auto', ip: v.ip || (m === 'auto' ? '' : (p.cur ?? '')) })}
          options={[
            ['auto', t('net.dhcp')],
            ['static', t('net.static')],
          ]}
        />
      </div>
      {!v.dhcp && (
        <div className="grid2">
          {(['ip', 'mask', 'gateway', 'dns'] as const).map((k) => {
            const e = err[k] ? t(err[k]) : null
            return (
              <Field
                key={k}
                id={`${id}-${k}`}
                label={t(LABEL[k])}
                err={e}
                help={k === 'ip' ? t('net.cidr') : undefined}
              >
                <input
                  {...describedBy(`${id}-${k}`, e)}
                  className="in mono"
                  inputMode="decimal"
                  value={v[k]}
                  onChange={(ev) => set({ ...v, [k]: ev.target.value })}
                  onBlur={(ev) => {
                    if (k !== 'ip') return
                    const c = splitCidr(ev.target.value)
                    if (c.mask) set({ ...v, ip: c.ip, mask: c.mask })
                  }}
                />
              </Field>
            )
          })}
        </div>
      )}
    </div>
  )
}

const JOIN_TEXT: Record<string, Key> = {
  lost: 'wifi.lost',
  'wrong password': 'wiz.test_bad',
  'network not found': 'wifi.e_found',
  'weak signal': 'wifi.e_weak',
  'no connection': 'wifi.e_weak',
  'no address': 'wifi.e_dhcp',
  'not saved': 'wifi.e_save',
}
/** The message for a failed join, from the firmware's join_error. */
export const joinText = (t: (k: Key) => string, e: string) => t(JOIN_TEXT[e] ?? 'wifi.e_other')

/** POST /api/wifi/join, then the status until the device says ok or failed (at most 20 s). 'lost' means the
 *  page lost the device on the way, which happens when it is reached over the WLAN being changed. */
export async function joinWifi(w: WifiChoice): Promise<string | null> {
  await api.wifiJoin(w.ssid, w.pass, w.bssid)
  let seen = false
  for (let i = 0; i < 20; i++) {
    await new Promise((r) => setTimeout(r, 1000))
    seen = (await refreshStatus()) || seen
    const j = getState().status.network?.wlan
    if (j?.join === 'ok') return null
    if (j?.join === 'failed') return j.join_error || 'failed'
  }
  return seen ? 'timeout' : 'lost'
}

export function Network() {
  const { t, go, act, ask } = useUi()
  const st = useStore((s) => s.status)
  const cfg = useStore((s) => s.config)
  const n = st.network
  const hasLan = !n || !!n.lan
  const hasWlan = !n || !!n.wlan
  const base = {
    name: cfg?.name ?? '',
    ntp: cfg?.ntp_server ?? '',
    lan: cfg?.lan ?? EMPTY,
    wlan: cfg?.wlan ?? EMPTY,
    wifi: { ssid: cfg?.wifi_ssid ?? '', pass: '', bssid: cfg?.wifi_bssid ?? '' },
    wifi2: { ssid: cfg?.wifi2_ssid ?? '', pass: '', bssid: '' },
  }
  // Only the fields the person touched, over the live values: a save never sends back a stale copy.
  const [d, setD] = useState<Partial<typeof base>>({})
  const [expert, setExpert] = useState(() => ls.get('dc.bssid', false))
  const [joinErr, setJoinErr] = useState<string | null>(null)
  const [err2, setErr2] = useState<string | null>(null)
  const [open2, setOpen2] = useState(false)
  const [openW, setOpenW] = useState(false)
  const v = { ...base, ...d }
  const set = (x: Partial<typeof base>) => setD((o) => ({ ...o, ...x }))
  const same = (a: unknown, b: unknown) => JSON.stringify(a) === JSON.stringify(b)
  const err = { lan: ipErrors(v.lan), wlan: ipErrors(v.wlan), name: cfg ? nameError(v.name) : null }
  const wifiChanged = v.wifi.ssid !== base.wifi.ssid || v.wifi.bssid !== base.wifi.bssid || !!v.wifi.pass
  const wifi2Changed = v.wifi2.ssid !== base.wifi2.ssid || !!v.wifi2.pass
  const patch = {
    ...(d.name !== undefined && v.name !== base.name ? { name: v.name } : {}),
    ...(d.ntp !== undefined && v.ntp !== base.ntp ? { ntp_server: v.ntp } : {}),
    ...(hasLan && d.lan && !same(v.lan, base.lan) ? { lan: v.lan } : {}),
    ...(d.wlan && !same(v.wlan, base.wlan) ? { wlan: v.wlan } : {}),
  }
  const restart = Object.keys(patch).length > 0
  const changed = restart || wifi2Changed
  const where = reachList(st, !!cfg?.https_only, v.name, patch)
  useDraft('network', {
    dirty: changed || wifiChanged,
    restart,
    reset: () => {
      setD({})
      setJoinErr(null)
      setErr2(null)
    },
    saved: () => setD({}),
    check: () => {
      const bad = (hasLan ? (['lan', 'wlan'] as const) : (['wlan'] as const)).find((k) => Object.keys(err[k]).length)
      const wifiBad = wifiChanged && wifiError(v.wifi.ssid, v.wifi.pass, securedWifi(wifiScanAtom.get(), v.wifi.ssid))
      const wifi2Bad =
        wifi2Changed &&
        !!v.wifi2.ssid &&
        wifiError(v.wifi2.ssid, v.wifi2.pass, securedWifi(wifiScanAtom.get(), v.wifi2.ssid))
      if (!bad && !err.name && !wifiBad && !wifi2Bad) return true
      go('network')
      if (wifiBad) setJoinErr(t(wifiBad))
      if (wifi2Bad) setErr2(t(wifi2Bad))
      setTimeout(() => {
        const r = bad
          ? document.getElementById(`row-${bad}`)
          : wifiBad || wifi2Bad
            ? document.getElementById('row-wlan')
            : null
        if (r instanceof HTMLDetailsElement) r.open = true
        const r2 = wifi2Bad ? document.getElementById('row-wifi2') : null
        if (r2 instanceof HTMLDetailsElement) r2.open = true
        document.querySelector<HTMLElement>('#card-conn [aria-invalid="true"], #name[aria-invalid="true"]')?.focus()
      }, 80)
      return false
    },
    confirm: {
      title: t('cf.net'),
      body: (
        <>
          <p>{t('cf.net_b')}</p>
          {where.map((w) => (
            <code key={w}>{w}</code>
          ))}
        </>
      ),
    },
    patch: { ...patch, ...(wifi2Changed ? { wifi2_ssid: v.wifi2.ssid, wifi2_pass: v.wifi2.pass } : {}) },
    // POST /api/wifi/join tests a new Wi-Fi and saves it only when it works, so a typo keeps the old network.
    prepare: async () => {
      if (!wifiChanged || !v.wifi.ssid) return true
      setJoinErr(null)
      const e = await joinWifi(v.wifi)
      if (e === null) {
        await refreshConfig()
        if (!restart) setD(({ wifi: _w, ...o }) => o)
        return true
      }
      setJoinErr(joinText(t, e))
      return false
    },
  })
  const lanSt = !n?.lan?.cable ? (
    <>
      <SIcon icon={Unplug} size={15} />
      {t('meter.no_cable')}
    </>
  ) : n.lan.dead ? (
    <>
      <SIcon icon={CircleAlert} tone="bad" size={15} />
      {t('meter.dead')}
    </>
  ) : (
    <>
      <span className="mono">{n.lan.ip}</span> · {t(base.lan.dhcp ? 'net.addr_auto' : 'net.addr_static')}
    </>
  )
  const w = n?.wlan
  const wlanSt = w?.ip ? (
    <>
      <span className="mono">{w.ssid}</span>
      {w.backup && <span className="tag warn">{t('wifi2.in_use')}</span>}
      {w.rssi ? (
        <>
          {` · ${t(sigWord(w.rssi))}`}
          <span className="wide mono">{` (${w.rssi} dBm)`}</span>
        </>
      ) : null}
    </>
  ) : (
    t('arm.off')
  )
  return (
    <fieldset className="cards gate" disabled={!cfg}>
      <Card id="card-conn" icon={NetIcon} title={t('net.conn')}>
        <>
          {hasLan && (
            <Row
              id="row-lan"
              group="net"
              icon={EthernetPort}
              tone={!n?.lan?.cable ? '' : n.lan.dead ? 'bad' : 'ok'}
              title={t('net.lan')}
              status={lanSt}
              open={!base.lan.dhcp}
            >
              <NetBlock id="lan" v={v.lan} set={(lan) => set({ lan })} err={err.lan} cur={n?.lan?.ip} />
            </Row>
          )}
          {hasWlan && (
            <Row
              id="row-wlan"
              group="net"
              icon={Wifi}
              tone={w?.ip ? (w.backup || (w.rssi ?? 0) < -72 ? 'warn' : 'ok') : ''}
              title={t('net.wlan')}
              status={wlanSt}
              open={!base.wlan.dhcp}
              onToggle={setOpenW}
            >
              <Switch
                id="wifi-x"
                on={expert}
                onChange={(x) => {
                  setExpert(x)
                  ls.set('dc.bssid', x)
                }}
                label={t('wifi.expert')}
                hint={t('wifi.expert_h')}
              />
              {expert && w?.bssid && (
                <p className="small muted">{t('wifi.joined', { b: w.bssid, c: w.channel ?? '', r: w.rssi ?? '' })}</p>
              )}
              {/* a scan holds the device's web server for about 3 s: only for someone who opened the row */}
              {openW && (
                <WifiPicker
                  id="wifi"
                  expert={expert}
                  value={v.wifi}
                  current={w?.backup ? undefined : w?.ssid}
                  saved={cfg?.wifi_ssid}
                  curBssid={w?.bssid}
                  err={joinErr}
                  onChange={(wifi) => {
                    setJoinErr(null)
                    set({ wifi })
                  }}
                />
              )}
              {cfg?.wifi_ssid && (
                <Btn
                  id="wifi-forget"
                  kind="ghost"
                  icon={WifiOff}
                  onClick={async () => {
                    const lan = !!(n?.lan?.cable && !n.lan.dead && n.lan.ip)
                    const ok = await ask({
                      title: t('wifi.forget_t', { s: cfg.wifi_ssid }),
                      body: t(lan ? 'wifi.forget_b' : hasLan ? 'wifi.forget_b_none' : 'wifi.forget_b_wlan'),
                      ok: t('wifi.forget'),
                      danger: true,
                    })
                    if (!ok) return
                    await act(async () => {
                      await putConfig({ wifi_ssid: '', wifi_pass: '', wifi_bssid: '' })
                      setD(({ wifi: _gone, ...rest }) => rest) // an unsaved pick must not bring a Wi-Fi back
                      setJoinErr(null)
                    })
                  }}
                >
                  {t('wifi.forget_btn')}
                </Btn>
              )}
              {cfg?.wifi_ssid && (
                <Row
                  id="row-wifi2"
                  icon={WifiSync}
                  tone={w?.backup ? 'warn' : undefined}
                  title={t('wifi2.title')}
                  status={
                    cfg.wifi2_ssid ? (
                      <>
                        <span className="mono">{cfg.wifi2_ssid}</span>
                        {w?.backup && <span className="tag warn">{t('st.connected')}</span>}
                      </>
                    ) : (
                      t('arm.off')
                    )
                  }
                  onToggle={setOpen2}
                >
                  <p className="small muted">{t('wifi2.help')}</p>
                  {open2 && (
                    <WifiPicker
                      id="wifi2"
                      noBand
                      value={v.wifi2}
                      current={w?.backup ? w.ssid : undefined}
                      err={err2}
                      onChange={(wifi2) => {
                        setErr2(null)
                        set({ wifi2: { ...wifi2, bssid: '' } })
                      }}
                    />
                  )}
                  {cfg.wifi2_ssid && (
                    <Btn
                      id="wifi2-remove"
                      kind="ghost"
                      icon={WifiOff}
                      onClick={async () => {
                        const ok =
                          !w?.backup ||
                          (await ask({
                            title: t('wifi2.remove_t'),
                            body: t(hasLan ? 'wifi2.remove_b' : 'wifi2.remove_b_wlan', { s: cfg.wifi_ssid }),
                            ok: t('wifi2.remove'),
                            danger: true,
                          }))
                        if (!ok) return
                        await act(async () => {
                          await putConfig({ wifi2_ssid: '', wifi2_pass: '' })
                          setD(({ wifi2: _gone, ...rest }) => rest)
                          setErr2(null)
                        })
                      }}
                    >
                      {t('wifi2.remove')}
                    </Btn>
                  )}
                </Row>
              )}
              <NetBlock id="wlan" v={v.wlan} set={(wlan) => set({ wlan })} err={err.wlan} cur={n?.wlan?.ip} />
            </Row>
          )}
        </>
        <Field id="ntp" label={t('net.ntp')} hint={t('net.ntp_h')}>
          <input
            {...describedBy('ntp', null, t('net.ntp_h'))}
            className="in mono"
            maxLength={63}
            pattern="[A-Za-z0-9.:\x2d]*"
            value={v.ntp}
            onChange={(e) => set({ ntp: e.target.value.trim() })}
            spellCheck={false}
          />
        </Field>
      </Card>
      <Card id="card-names" icon={TagIcon} title={t('net.names')}>
        <Field
          id="name"
          label={t('net.name')}
          hint={v.name !== base.name ? t('net.name_ca') : undefined}
          err={err.name && t(err.name)}
        >
          <input
            {...describedBy('name', err.name && t(err.name), v.name !== base.name)}
            className="in mono"
            maxLength={31}
            pattern={NAME_RE.source}
            value={v.name}
            onChange={(e) => set({ name: e.target.value.trim() })}
            spellCheck={false}
          />
        </Field>
        {(() => {
          const sch = cfg?.https_only ? 'https' : 'http'
          const n = st.network
          const rows: [string, string, string?][] = [
            ...(n?.lan?.cable && n.lan.ip ? [[t('net.at_lan'), `${sch}://${n.lan.ip}`] as [string, string]] : []),
            ...(n?.wlan?.ip ? [[t('net.at_wlan'), `${sch}://${n.wlan.ip}`] as [string, string]] : []),
            ...(base.name
              ? [[t('net.at_mdns'), `${sch}://${base.name}.local`, t('net.at_mdns_h')] as [string, string, string]]
              : []),
          ]
          return rows.map(([label, u, hint]) => (
            <div key={u} className="field">
              <span className="flabel">{label}</span>
              <CopyField value={u} link />
              {hint && <span className="hint">{hint}</span>}
            </div>
          ))
        })()}
      </Card>
    </fieldset>
  )
}

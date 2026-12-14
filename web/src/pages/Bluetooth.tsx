import { Bluetooth } from 'lucide-react'
import { api } from '../api/client'
import { expectRestart } from '../app/connection'
import { useStore } from '../app/store'
import { useUi } from '../app/ui'
import { Card } from '../components/Card'
import { Help, Switch } from '../components/controls'

export function BluetoothCard() {
  const { t, act, ask } = useUi()
  const b = useStore((s) => s.status.bluetooth_proxy)
  const net = useStore((s) => s.status.network)
  if (!b) return null
  const on = b.state !== 'off'
  const toggle = async (next: boolean) => {
    const title = t(next ? 'cf.bt_on' : 'cf.bt_off')
    if (!(await ask({ title, body: t('cf.mt_off_b'), ok: t('btn.restart'), danger: !next }))) return
    await act(async () => {
      if ((await api.putConfig({ bluetooth_proxy: next })).restart) expectRestart()
    })
  }
  return (
    <Card
      id="card-bluetooth"
      icon={Bluetooth}
      title={t('bt.title')}
      right={<Help right label={t('bt.title')} text={t('bt.intro')} />}
    >
      <Switch id="bluetooth-on" on={on} onChange={toggle} label={t('bt.on')} />
      {b.state === 'on' && (
        <p className="small muted" id="bluetooth-state">
          {t('bt.running', { n: b.connections, limit: b.limit })}
        </p>
      )}
      {b.state === 'on' && net?.wlan?.ip && (!net.lan?.ip || net.lan.dead) && (
        <p className="small muted" id="bluetooth-wlan-only">
          {t('bt.wlan_only')}
          {net.lan && ` ${t('bt.wlan_cable')}`}
        </p>
      )}
      {b.state === 'starting' && <p className="small muted">{t('bt.starting')}</p>}
      {b.state === 'no_bt' && <p className="warnline">{t('bt.no_bt')}</p>}
      {b.state === 'error' && <p className="warnline">{t('bt.failed')}</p>}
    </Card>
  )
}

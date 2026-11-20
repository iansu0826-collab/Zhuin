import { atom, read, update } from 'claude-code'
import type { Register, SessionUsage } from 'claude-code'

import type { Usage } from '../types'

const usage = atom({ plugin: 'zhuin-usage-band', key: 'usage' } as const, null)
const isHidden = atom({ plugin: 'zhuin-usage-band', key: 'isHidden' } as const, false)

function toUsage(s: SessionUsage, at: number): Usage {
  const five = s.rateLimits.find(r => r.kind === 'five_hour')
  const reset = five?.resetsAt ? Date.parse(five.resetsAt) : NaN
  return {
    percent: five ? five.percentUsed : null,
    resetsAt: Number.isNaN(reset) ? null : reset,
    usd: s.cost?.usd ?? 0,
    at,
  }
}

function untilReset(resetsAt: number, now: number): string {
  const mins = Math.max(Math.ceil((resetsAt - now) / 60_000), 0)
  const h = Math.floor(mins / 60)
  const m = mins % 60
  return h > 0 ? `${h} 小時 ${m} 分後重置` : `${m} 分後重置`
}

export const register: Register = on => {
  // Skip when this machine already loads the global usage-band mod (CLAUDE_CODE_PLUGIN_DIRS),
  // so a local Zhuin session shows one bar, and cloud sessions show this one.
  let isDuplicate = false

  on('session.start', async ($, e, next) => {
    const dirs = (await $.env.get('CLAUDE_CODE_PLUGIN_DIRS')) ?? ''
    isDuplicate = /usage-band/.test(dirs)
    if (isDuplicate) {
      return next(e)
    }

    try {
      await $.command.register({ name: 'usage-bar', description: '顯示或隱藏輸入框上方的用量列' })
    } catch {
      // another copy of the mod already registered it
    }
    const s = await $.session.usage()
    const at = await $.clock.now()
    await update($, usage, () => toUsage(s, at))

    // Live refresh: re-read usage every 5 seconds so the bar and countdown stay current.
    $.clock.every(5_000, () => {
      void Promise.all([$.session.usage(), $.clock.now()]).then(([fresh, t]) =>
        update($, usage, () => toUsage(fresh, t)),
      )
    })

    return next(e)
  })

  on('command.run', { command: 'usage-bar' }, async $ => {
    const hidden = await update($, isHidden, h => !h)
    return { text: hidden ? '用量列已隱藏。' : '用量列已顯示。' }
  })

  on('tool.call', async ($, e, next) => {
    const result = await next(e)
    const s = await $.session.usage()
    const at = await $.clock.now()
    await update($, usage, () => toUsage(s, at))
    return result
  })

  on('turn.complete', async ($, e, next) => {
    const result = await next(e)
    const s = await $.session.usage()
    const at = await $.clock.now()
    await update($, usage, () => toUsage(s, at))
    return result
  })

  on('ui.render', { component: 'AbovePrompt' }, async ($, e, next) => {
    const u: Usage = (await read($, usage)) ?? { percent: null, resetsAt: null, usd: 0 }
    if (isDuplicate || e.props.hasSurvey || (await read($, isHidden))) {
      return next(e)
    }

    const { Box, Button, Text } = $.ui.resolve(e)
    const now = await $.clock.now()
    const pct = u.percent
    const color = pct === null ? undefined : pct >= 80 ? 'error' : pct >= 50 ? 'warning' : undefined

    return (
      <Box gap={2}>
        <Text dimColor>用量</Text>
        <Text>
          5 小時限制{' '}
          <Text bold color={color}>{pct === null ? '—' : `${Math.round(pct)}%`}</Text>
        </Text>
        {u.resetsAt != null && <Text dimColor>{untilReset(u.resetsAt, now)}</Text>}
        <Text>
          <Text dimColor>本對話 </Text>${u.usd.toFixed(2)}
        </Text>
        <Button key="hide" label="隱藏" onPress={() => update($, isHidden, () => true)} />
      </Box>
    )
  })
}

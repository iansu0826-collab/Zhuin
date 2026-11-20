import { expect, mock, test } from 'claude-code/testing'

const BAND = {
  plugin: 'zhuin-usage-band',
  component: 'AbovePrompt',
  props: {
    hasSurvey: false,
    isCollapsed: false,
    isWorking: false,
    maxRows: 10,
    bodyColumns: 100,
    scroll: { offset: 0, bodyRows: 9 },
    view: {},
  },
} as const

const NOW = Date.parse('2026-11-17T10:00:00Z')

test('the band shows the 5-hour limit', async ($, on) => {
  on('command.register', () => ({ value: { command: 'usage-bar' } }))
  on('env.get', () => ({ value: undefined }))
  on('session.start', (_, e) => ({ cwd: e.cwd }))
  on('clock.now', () => ({ value: NOW }))
  on('session.usage', () => ({
    value: {
      startedAt: 0,
      context: { window: 200000, tokens: 1000, percent: 0.5 },
      rateLimits: [{ kind: 'five_hour', percentUsed: 42, resetsAt: '2026-11-17T12:15:00Z' }],
      cost: { usd: 1.5 },
    },
  }))

  await $.session.start({ cwd: '/', surface: 'desktop', isInteractive: true })

  for (const surface of ['terminal', 'desktop'] as const) {
    const ui = await $.ui.mount({ ...BAND, surface })
    expect((await ui.find({ type: 'Text', text: /42%/ }))?.text).toContain('42%')
    expect((await ui.find({ type: 'Text', text: /重置/ }))?.text).toBe('2 小時 15 分後重置')
    await ui.unmount()
  }
})

test('the band shows before any limit is known', async ($, on) => {
  on('command.register', () => ({ value: { command: 'usage-bar' } }))
  on('env.get', () => ({ value: undefined }))
  on('session.start', (_, e) => ({ cwd: e.cwd }))
  on('clock.now', () => ({ value: NOW }))
  on('session.usage', () => ({
    value: { startedAt: 0, context: { window: 200000 }, rateLimits: [] },
  }))

  await $.session.start({ cwd: '/', surface: 'desktop', isInteractive: true })
  const ui = await $.ui.mount({ ...BAND, surface: 'desktop' })
  expect((await ui.find({ type: 'Text', text: /5 小時限制/ }))?.text).toContain('—')
  await ui.unmount()
})

test('the band updates by itself every few seconds', async ($, on) => {
  const clock = mock.clock(on, { now: NOW })
  let used = 10
  on('command.register', () => ({ value: { command: 'usage-bar' } }))
  on('env.get', () => ({ value: undefined }))
  on('session.start', (_, e) => ({ cwd: e.cwd }))
  on('session.usage', () => ({
    value: {
      startedAt: 0,
      context: { window: 200000 },
      rateLimits: [{ kind: 'five_hour', percentUsed: used, resetsAt: '2026-11-17T11:00:00Z' }],
    },
  }))

  await $.session.start({ cwd: '/', surface: 'desktop', isInteractive: true })
  const ui = await $.ui.mount({ ...BAND, surface: 'desktop' })
  expect((await ui.find({ type: 'Text', text: /%/ }))?.text).toContain('10%')

  used = 37
  await clock.advance(5_000)
  expect((await ui.find({ type: 'Text', text: /%/ }))?.text).toContain('37%')
  await ui.unmount()
})

test('the bar stays away when the global usage-band mod is loaded', async ($, on) => {
  on('env.get', () => ({ value: 'C:/Users/me/.claude/mods/usage-band' }))
  on('session.start', (_, e) => ({ cwd: e.cwd }))
  on('clock.now', () => ({ value: NOW }))
  on('ui.render', ($, e) => {
    const { Text } = $.ui.resolve(e)
    return <Text>engine</Text>
  })

  await $.session.start({ cwd: '/', surface: 'desktop', isInteractive: true })
  const ui = await $.ui.mount({ ...BAND, surface: 'desktop' })
  expect(await ui.find({ type: 'Text', text: /5 小時限制/ })).toBeUndefined()
  await ui.unmount()
})

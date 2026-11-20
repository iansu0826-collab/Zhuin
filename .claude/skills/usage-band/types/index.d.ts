export type Usage = { percent: number | null; resetsAt: number | null; usd: number; at?: number }

declare module 'claude-code' {
  interface PluginState {
    'zhuin-usage-band': { usage: Usage | null; isHidden: boolean }
  }
}

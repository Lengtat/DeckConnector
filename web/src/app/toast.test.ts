import { describe, expect, it, vi } from 'vitest'

vi.stubGlobal('location', { hash: '' })
const { dismissToast, toast, toastsAtom } = await import('./state')

describe('toast', () => {
  const first = () => toastsAtom.get()[0]?.id ?? 0
  it('runs done when a toast goes without its undo, also when a newer one pushes it out', () => {
    const done = vi.fn()
    toast('a', { done })
    dismissToast(first(), true)
    expect(done).not.toHaveBeenCalled()
    toast('b', { done })
    dismissToast(first())
    expect(done).toHaveBeenCalledTimes(1)
    toast('c', { done })
    toast('d')
    toast('e')
    expect(done).toHaveBeenCalledTimes(2)
  })
})

# Report a full delay window on its first delayed output

Issue: [flywheel-dag#102](https://github.com/tomlin256/flywheel-dag/issues/102).

For a delay of N, the Nth push fills the buffer but still emits the initial
value. Report N + 1 as the status capacity. Count the samples still buffered,
plus the emitted sample if warm. The existing warm flag distinguishes those
two states even when the emitted sample equals the initial value. No new
counter, snapshot key or change to `bufferedCount()` is needed.

Check the companion through the first delayed output and beyond, including
zero delay and refill after a restore from a shorter delay. Keep `ZScoreNode`
without a separate status: document that its score uses the window before the
current sample, while the stats' status includes that sample.

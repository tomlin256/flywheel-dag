# Restore feedback without delivering a sample twice

Issue: [flywheel-dag#111](https://github.com/tomlin256/flywheel-dag/issues/111).

An output callback that reports an EWMA should report its restored value.
A feedback edge from the same EWMA is different: its target may already
have consumed the value, or it may still be waiting for its next pull.
Skipping the first callback unconditionally loses the latter case and can
also skip a real change on the first cycle.

1. Give each feedback registration a store record keyed by both node names.
   Save the target's actual value, not just the producer's: its equality
   policy or an independent `set()` can make the two differ. Record whether
   the target is dirty and whether the edge delivered the producer's current
   published identity. No `eval()` is needed. Ordinary inputs are not saved.
2. Read the record with the other nodes, publish the input before consumers
   settle, and restore the delivered identity only for the corresponding
   restored producer. Normal callbacks and newly changed values remain due.
   A missing record keeps the old first-delivery behavior.
3. Compare a restarted EWMA/feedback/rolling-sum graph with an uninterrupted
   twin. Change registration order to checkpoint both consumed and pending
   feedback; compare the input, sum and window fill after idle and live steps.

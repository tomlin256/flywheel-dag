# Preserve nonfinite doubles in JSON snapshots

Issue: [flywheel-dag#104](https://github.com/tomlin256/flywheel-dag/issues/104).

1. Encode nonfinite doubles in the JSON state bag as `"NaN"`, `"Infinity"`
   and `"-Infinity"`, including inside vectors. Leave finite numbers and
   the envelope unchanged. Decode these exact strings only when reading a
   double. Legacy `null` is ambiguous and remains an error; NaN payloads
   are not part of the representation.
2. Save nonfinite published differences and delayed samples as values now
   that the store can represent them. Continue accepting older `standIn`
   markers and using them for values a double cannot reproduce.
3. Exercise the file round trip for an EWMA and a window with finite and
   nonfinite samples. Check supplementary outputs and malformed values.

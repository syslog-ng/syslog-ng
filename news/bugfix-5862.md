`format-json`: a double that is not finite (for example `1e400` parsed by `json-parser()`, or a NaN from OpenTelemetry)
is now written as the string `"inf"`, `"-inf"` or `"nan"` instead of a bare `inf`/`nan`, which is not valid JSON.

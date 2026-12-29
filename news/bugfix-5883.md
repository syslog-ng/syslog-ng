`webhook()`: Fixed `auth-token()` accepting any authentication scheme in the `Authorization` header. Only `Bearer`
(case-insensitive, per RFC 7235) is accepted now, and the token is compared in constant time.

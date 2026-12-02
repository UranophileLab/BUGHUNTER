# BugHunt (`bughunt`)

A standalone C11 static bug & security vulnerability scanner for **C/C++** and **Android (Java / Kotlin / AndroidManifest.xml / Gradle)** Git repositories.

## Build & Install

```bash
make
make install   # installs `bughunt` to ~/.local/bin so you can run it from any directory
```

## Usage

```bash
bughunt <gitlink>
```

Examples:

```bash
bughunt https://github.com/user/project.git
bughunt -s high --json https://github.com/user/project.git
bughunt -b main ./local-project
```

### Exit Codes

- `0` — Scan completed, no findings matching the severity threshold.
- `10` — Scan completed, one or more findings detected.
- `1` — Runtime / clone / I/O error.
- `2` — Invalid CLI arguments.

## Detectors

### C / C++
- **Unsafe / Deprecated Functions (`BH-SEC-001`..`007`)**: `gets`, `strcpy`, `strcat`, `sprintf`, `vsprintf`, unbounded `scanf("%s")` / `sscanf` / `fscanf`, `system`/`popen`, `mktemp`/`tmpnam`/`tempnam`, `strtok`, `atoi`/`atol`/`atof`.
- **Format String Vulnerabilities (`BH-SEC-010`)**: Non-literal format strings passed to `printf`, `fprintf`, `sprintf`, `snprintf`, `syslog`.
- **Memory & Pointer Safety (`BH-MEM-001`..`007`, `BH-NULL-001`)**:
  - Unchecked `malloc`/`calloc`/`realloc`/`strdup` dereference (`NULL` pointer dereference)
  - Potential memory leaks on scope exit or early `return`
  - Direct `p = realloc(p, ...)` self-assignment leak
  - Double-free & Use-After-Free
  - Mismatched C/C++ allocators/deallocators (`malloc`/`delete`, `new`/`free`, `new[]`/`delete`)
  - Returning pointer/reference to local stack variable or array
  - `sizeof(pointer)` instead of buffer/object size
- **Buffer Overflows (`BH-BUF-001`..`003`)**:
  - Off-by-one loop bounds (`for (...; i <= N; ...)` on `arr[N]`)
  - Incorrect `strncat(dst, src, sizeof(dst))`
  - Constant out-of-bounds / negative array indexing
- **Integer & Logic Bugs (`BH-INT-001`..`004`, `BH-LOG-001`..`005`)**:
  - Unchecked multiplication in `malloc(a * b)`
  - Unsigned `< 0` / `>= 0` tautological comparisons
  - Division/modulo by literal `0`
  - Assignment in condition `if (x = y)`
  - Suspicious empty semicolon `if (...);` / `for (...);` / `while (...);`
  - Bitwise `&`/`|` vs `==`/`!=` precedence bug
  - Unreachable code after `return`/`break`/`continue`/`goto`

### Android / Java / Kotlin
- **AndroidManifest.xml (`BH-AND-001`..`006`, `BH-AND-010`)**: Exported `<service>`/`<receiver>`/`<provider>`/`<activity>` without `android:permission`, `android:usesCleartextTraffic="true"`, `android:debuggable="true"`, `android:allowBackup="true"`, `grantUriPermissions`, and `minifyEnabled false` in release Gradle builds.
- **Security (`BH-JKT-001`..`008`, `BH-JKT-013`, `BH-JKT-014`)**: Hardcoded secrets/API keys, empty `X509TrustManager` / `HostnameVerifier` returning `true` / `SslErrorHandler.proceed()`, insecure `WebView` settings, SQL injection in `rawQuery`/`execSQL`/`executeQuery`, command injection in `Runtime.exec`/`ProcessBuilder`, Intent redirection (`getParcelableExtra` -> `startActivity`) & `PendingIntent.FLAG_MUTABLE`, weak crypto (`MD5`/`SHA-1`/`AES` ECB/`DES`/`RC4`), cleartext `http://` URLs, sensitive data in `Log.*`, and `ObjectInputStream.readObject()`/`DexClassLoader`.
- **Reliability & Bugs (`BH-JKT-009`..`012`, `BH-JKT-016`)**: Empty `catch` blocks, Java `String` `==`/`!=` comparison, Kotlin `!!` non-null assertions, unclosed `Cursor`/`FileInputStream`/`BufferedReader`, division by `0`, and empty control semicolons.

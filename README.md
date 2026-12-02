# BUGHUNTER

A static bug & security vulnerability scanner written in C11 (`bughunt-cli`) for scanning **C/C++** and **Android (Java / Kotlin / AndroidManifest.xml / Gradle)** Git repositories directly from the command line.

## Repository Structure

```text
BUGHUNTER/
├── bughunt-cli/       # Standalone C11 static analyzer (`bughunt`)
│   ├── include/       # Public headers (bughunt.h)
│   ├── src/           # Lexer, C/C++ analyzer, Android analyzer, Git clone, CLI
│   ├── tests/         # Automated ASan/UBSan test suite & sample files
│   ├── Makefile
│   └── README.md
└── app/               # Android Studio Gradle/JNI module
```

## Quick Start

### 1. Build & Install

```bash
cd bughunt-cli
make
make install   # installs `bughunt` into ~/.local/bin
```

Optionally create a symlink at the repo root if you want `./bughunt` from `BUGHUNTER/`:

```bash
ln -sf bughunt-cli/bughunt bughunt
```

### 2. Run a Scan

```bash
# Scan a remote Git repository
bughunt https://github.com/UranophileLab/RPhone.git

# Or using the root symlink
./bughunt https://github.com/user/repo.git

# Scan a local directory
bughunt ./path/to/project
```

### CLI Options

| Option | Description |
| --- | --- |
| `-b, --branch <name>` | Clone a specific branch or tag |
| `-s, --severity <level>` | Minimum severity: `low`, `medium`, `high`, `critical` (default: `low`) |
| `-j, --json` | Output report in JSON format |
| `-k, --keep` | Keep the temporary cloned directory after scanning |
| `--no-color` | Disable ANSI color output |
| `-v, --verbose` | Show `git clone` progress and analyzed files |
| `-h, --help` | Show help message |

### Exit Codes

- `0` — Scan completed with no findings matching the severity threshold
- `10` — Scan completed with one or more findings detected
- `1` — Runtime / clone / I/O error
- `2` — Invalid CLI arguments

## Supported Detectors

### C / C++ (`src/analyzer.c`)
- **Unsafe / Deprecated Functions (`BH-SEC-001`..`007`)**: `gets`, `strcpy`, `strcat`, `sprintf`/`vsprintf`, unbounded `scanf("%s")` / `sscanf` / `fscanf`, `system`/`popen`, `mktemp`/`tmpnam`/`tempnam`, `strtok`, `atoi`/`atol`/`atof`.
- **Format String Vulnerabilities (`BH-SEC-010`)**: Non-literal format strings in `printf`, `fprintf`, `sprintf`, `snprintf`, `syslog`.
- **Memory & Pointer Safety (`BH-MEM-001`..`007`, `BH-NULL-001`)**: Unchecked `malloc`/`calloc`/`realloc`/`strdup` dereference, scope-exit & early-return leaks, direct `p = realloc(p, ...)` leaks, double-free, use-after-free, mismatched `malloc`/`delete` & `new[]`/`delete`, returning `&local` stack pointers, and `sizeof(pointer)`.
- **Buffer Bounds & Logic (`BH-BUF-001`..`003`, `BH-INT-001`..`004`, `BH-LOG-001`..`005`)**: Off-by-one `for (...; i <= N; ...)` on `arr[N]`, constant out-of-bounds/negative indexing, `strncat(..., sizeof(dst))`, unchecked multiplication in `malloc(a * b)`, unsigned `< 0` / `>= 0`, division by `0`, `if (x = y)`, `if (...);`, `&`/`|` vs `==`/`!=` precedence traps, and unreachable code.

### Android / Java / Kotlin (`src/android_analyzer.c`)
- **AndroidManifest.xml & Gradle (`BH-AND-001`..`006`, `BH-AND-010`)**: Exported components without `android:permission`, `android:usesCleartextTraffic="true"`, `android:debuggable="true"`, `android:allowBackup="true"`, `grantUriPermissions`, and `minifyEnabled false` in release builds.
- **Security (`BH-JKT-001`..`008`, `BH-JKT-013`, `BH-JKT-014`)**: Hardcoded secrets/API keys, empty `X509TrustManager` / `HostnameVerifier` returning `true` / `SslErrorHandler.proceed()`, insecure `WebView` settings, SQL injection in `rawQuery`/`execSQL`/`executeQuery`, command injection in `Runtime.exec`/`ProcessBuilder`, Intent redirection & `PendingIntent.FLAG_MUTABLE`, weak crypto (`MD5`/`SHA-1`/`AES` ECB/`DES`/`RC4`), cleartext `http://` URLs, sensitive data in `Log.*`, and `ObjectInputStream.readObject()`/`DexClassLoader`.
- **Reliability & Bugs (`BH-JKT-009`..`012`, `BH-JKT-016`)**: Empty `catch` blocks, Java `String` `==`/`!=` comparisons, Kotlin `!!` assertions, unclosed `Cursor`/`FileInputStream`/`BufferedReader`, division by `0`, and empty control semicolons.

## Running Tests

```bash
cd bughunt-cli
make test
```

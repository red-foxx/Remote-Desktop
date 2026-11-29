# RemoteDesktopCLI

RemoteDesktopCLI is a C++17 remote-desktop program with an Express/MongoDB registration and logging API plus a secure WebSocket relay. Both computers make outbound WSS connections to the service, which pairs them by a six-digit session code and forwards the existing binary screen/input packets. Neither endpoint needs inbound port forwarding. The relay does carry all screen and input data, so its bandwidth and uptime matter.

## 1. Configure MongoDB Atlas

1. Create a free MongoDB Atlas cluster and a database user with read/write access.
2. In **Network Access**, allow the deployed API to reach the cluster. For a small demo, `0.0.0.0/0` is simplest, but restrict this to known addresses when possible.
3. Choose **Connect > Drivers**, select Node.js, and copy the connection string. Replace the password placeholder with the database user's password. URL-encode special characters in the password.
4. Use a database name in the URI, for example `mongodb+srv://USER:PASSWORD@CLUSTER.mongodb.net/remoteDesktop?retryWrites=true&w=majority`.

The API requires `MONGODB_URI` in its environment. A template is in [server/.env.example](server/.env.example). Do not commit a real URI or `.env` file.

## 2. Run or deploy the API and relay

For local development:

```bash
cd server
npm install
```

Set `MONGODB_URI` in `server/.env`, then run `npm start`. The HTTP API and WebSocket relay share port `3000`; test `http://localhost:3000/health`. The WebSocket endpoint is `ws://localhost:3000/relay` (the C++ client derives this endpoint from the configured API URL).

For Render, create a **Web Service** from this repository, set **Root Directory** to `server`, **Build Command** to `npm install`, and **Start Command** to `npm start`. Add `MONGODB_URI` in the service's environment variables. Render terminates public TLS and forwards WebSocket upgrades to the Node service, so use the service's public HTTPS origin; the C++ client converts it to `wss://.../relay`. Free instances can spin down and disconnect idle sessions, and service plan limits can change; a free deployment is not an uptime guarantee. Railway can use the same root directory, start command, and environment variable.

Pending codes and live socket pairs are held in the Node process memory. Run a single service instance; restarting or scaling it disconnects active sessions and invalidates pending codes. User profiles and ended session logs persist in MongoDB.

The deployed service URL is the API base URL entered on the C++ app's first run, such as `https://your-service.onrender.com`. It can also be overridden with `REMOTE_DESKTOP_API_URL`. This same public URL is the relay address; there is no separate host address or `55555` port exposure.

## 3. Build the C++ app

The C++ client uses libcurl for HTTPS registration and WSS transport. WebSocket support requires libcurl 7.86.0 or newer. CMake also requires FFmpeg development libraries (`avcodec`, `avformat`, `avutil`, and `swscale`). Windows capture uses DXGI Desktop Duplication and links `d3d11` and `dxgi`.

Linux:

```bash
sudo apt update
sudo apt install -y build-essential cmake libsdl2-dev libx11-dev libxtst-dev libcurl4-openssl-dev
cmake -S . -B build
cmake --build build
./build/bin/RemoteDesktopCLI
```

Windows with MSYS2 UCRT64 / MinGW:

```bash
pacman -S mingw-w64-ucrt-x86_64-curl mingw-w64-ucrt-x86_64-ffmpeg
cmake -S . -B build -G "MinGW Makefiles"
cmake --build build
./build/bin/RemoteDesktopCLI.exe
```

Install the SDL2 development package as well. Run the built program where the libcurl runtime DLL can be found, for example from the MSYS2 UCRT64 terminal.

### Local capture/codec pipeline test

On Windows, run this from an interactive desktop session (DXGI Desktop Duplication cannot capture a locked desktop):

```bash
./build/bin/RemoteDesktopCLI.exe --video-test 120 capture.h264 decoded.bgra
```

This captures up to 120 frames at 60 fps, encodes an Annex-B H.264 file, then decodes that file and writes tightly packed BGRA frames to `decoded.bgra`. The raw file has no per-frame headers; its frame size is `width * height * 4`, using the resolution printed on success. FFmpeg tries NVENC, QSV, then AMF, and warns before falling back to a low-latency `libx264` configuration. The DXGI test currently reads the captured GPU texture back to CPU memory before NV12 conversion; it is a functional pipeline baseline, not a zero-copy implementation or a promise of sub-20-ms latency. Hardware encoder/decoder availability depends on the FFmpeg build, GPU, and driver.

On first run, enter the public service URL, name, and email. The app stores `name`, `email`, `uniqueId`, and `apiUrl` in `config.txt` in its current working directory. That file is ignored by git. Choose **Host** to receive a six-digit code; on the other computer choose **Connect** and enter that code. Both apps connect outbound to the relay. Session codes expire after 15 minutes and only one client is paired to each host session.

## 4. Test across networks

1. Deploy the API/relay and configure both app instances with its public HTTPS URL. Register a separate email on each computer.
2. On the host, start Host mode. It connects to the relay and waits; share the displayed six-digit code with the client.
3. On a different internet connection, start Client mode and enter the code. The relay pairs the two sockets and begins forwarding binary packets.
4. Close either app to end the session. Confirm `/api/stats` shows session totals and average duration; `SessionLogs` records session start/end, duration, and status.

This removes router port forwarding, but no software can promise operation through every network: some college/corporate proxies block WebSockets, TLS inspection can interfere, and Render free instances may sleep or disconnect. If a network blocks outbound WSS, test another network or deploy the same service on a provider that permits long-lived WebSocket connections. All desktop data is encrypted in transit by WSS, but application-level authentication and protection against session-code guessing remain basic; use only for trusted demonstrations.

Linux screen capture/input currently require an X11 session; Wayland is not supported by the existing implementation.

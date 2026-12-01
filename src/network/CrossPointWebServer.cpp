#include "CrossPointWebServer.h"

#include <ArduinoJson.h>
#include <DeviceProfile.h>
#include <FsHelpers.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <NearbyTransfer.h>  // crc32Update: the one CRC32 already in the firmware
#include <WiFi.h>
#include <esp_efuse.h>
#include <esp_efuse_table.h>
#include <fcntl.h>
#include <lwip/sockets.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstring>

#include "CrossPointSettings.h"
#include "FetchUrlPolicy.h"
#include "FontInstaller.h"
#include "HttpDownloader.h"
#include "OpdsServerStore.h"
#include "OpdsTokenStore.h"
#include "ProtectedPaths.h"
#include "ReaderPresetStore.h"
#include "RecentBooksStore.h"
#include "SdCardFontSystem.h"
#include "SettingsList.h"
#include "UploadPath.h"
#include "WebDAVHandler.h"
#include "WifiCredentialStore.h"
#include "WsIdleClients.h"
#include "frontlight/ApplyFrontlightSetting.h"
#include "html/FilesPageHtml.generated.h"
#include "html/FontsPageHtml.generated.h"
#include "html/HomePageHtml.generated.h"
#include "html/SettingsPageHtml.generated.h"
#include "html/js/epub_optimizerJs.generated.h"
#include "html/js/jszip_minJs.generated.h"
#include "sleep/SleepWallpaperIndexStore.h"
#include "util/BookCacheUtils.h"
#include "util/PartialUploads.h"
#include "util/TaskWatchdog.h"
#ifdef CROSSPOINT_TTF_READER
#include <TtfFamilyScan.h>
#endif

namespace {
constexpr uint16_t UDP_PORTS[] = {54982, 48123, 39001, 44044, 59678};
constexpr uint16_t LOCAL_UDP_PORT = 8134;

// .ttf/.otf font uploads: only builds with the SD-card TTF reader (the X4 Pro)
// can render them, so every other build neither offers nor accepts them.
#ifdef CROSSPOINT_TTF_READER
constexpr bool kVectorFontUploads = true;
#else
constexpr bool kVectorFontUploads = false;
#endif

// Static pointer for WebSocket callback (WebSocketsServer requires C-style callback)
CrossPointWebServer* wsInstance = nullptr;

// millis() of each WebSocket client's last event, 0 for a free slot.
uint32_t wsLastActivity[WEBSOCKETS_SERVER_CLIENT_MAX] = {};

// WebSocket upload state
HalFile wsUploadFile;
String wsUploadFileName;
String wsUploadPath;
// An upload is written to "<name>.part" and only takes its real name once every
// byte has arrived. Nothing that lists books looks at that extension, so a
// transfer cut off half way leaves no half-book in the library, and the bytes
// stay on the card for the next attempt to carry on from.
String wsUploadFinalPath;
String wsUploadPartialPath;
// Set between offering a resume and the browser saying whether it wants it. The
// browser is the only side holding the source bytes, so it is the side that
// checks the partial is really the head of the file it is about to send.
size_t wsUploadResumeOffered = 0;
bool wsUploadAwaitingSeek = false;
size_t wsUploadSize = 0;
size_t wsUploadReceived = 0;
unsigned long wsUploadStartTime = 0;
bool wsUploadInProgress = false;
uint8_t wsUploadClientNum = 255;  // 255 = no active upload client
size_t wsLastProgressSent = 0;
String wsLastCompleteName;
size_t wsLastCompleteSize = 0;
unsigned long wsLastCompleteAt = 0;

String normalizeWebPath(const String& inputPath) { return FsHelpers::normaliseWebPath(inputPath.c_str()).c_str(); }

// Parses the request's JSON body into doc; on failure answers 400 and returns false.
bool parseJsonBody(WebServer& server, JsonDocument& doc) {
  if (!server.hasArg("plain")) {
    server.send(400, "text/plain", "Missing JSON body");
    return false;
  }
  const DeserializationError err = deserializeJson(doc, server.arg("plain"));
  if (err) {
    server.send(400, "text/plain", String("Invalid JSON: ") + err.c_str());
    return false;
  }
  return true;
}
}  // namespace

// File listing page template - now using generated headers:
// - HomePageHtml (from html/HomePage.html)
// - FilesPageHeaderHtml (from html/FilesPageHeader.html)
// - FilesPageFooterHtml (from html/FilesPageFooter.html)
CrossPointWebServer::CrossPointWebServer() {}

CrossPointWebServer::~CrossPointWebServer() { stop(); }

void CrossPointWebServer::begin() {
  if (running) {
    LOG_DBG("WEB", "Web server already running");
    return;
  }

  // Check if we have a valid network connection (either STA connected or AP mode)
  const wifi_mode_t wifiMode = WiFi.getMode();
  const bool isStaConnected = (wifiMode & WIFI_MODE_STA) && (WiFi.status() == WL_CONNECTED);
  const bool isInApMode = (wifiMode & WIFI_MODE_AP) && (WiFi.softAPgetStationNum() >= 0);  // AP is running

  if (!isStaConnected && !isInApMode) {
    LOG_DBG("WEB", "Cannot start webserver - no valid network (mode=%d, status=%d)", wifiMode, WiFi.status());
    return;
  }

  // Store AP mode flag for later use (e.g., in handleStatus)
  apMode = isInApMode;

  LOG_DBG("WEB", "[MEM] Free heap before begin: %d bytes", ESP.getFreeHeap());
  LOG_DBG("WEB", "Network mode: %s", apMode ? "AP" : "STA");

  LOG_DBG("WEB", "Creating web server on port %d...", port);
  server = makeUniqueNoThrow<WebServer>(port);
  if (!server) {
    LOG_ERR("WEB", "OOM: WebServer");
    return;
  }

  server->addMiddleware([this](WebServer&, Middleware::Callback next) {
    noteActivity();
    const bool handled = next();
    noteActivity();
    return handled;
  });

  // Start at full radio power for initial page/mDNS responsiveness; handleClient()
  // drops STA mode to WIFI_PS_MIN_MODEM after 15 s idle and restores WIFI_PS_NONE
  // when traffic resumes.
  WiFi.setSleep(WIFI_PS_NONE);
  powerSave.reset(millis());
  // Default varies by ESP32 core version. The activity's loss-recovery loop
  // relies on driver retries during transient disconnects.
  WiFi.setAutoReconnect(true);

  // Note: WebServer class doesn't have setNoDelay() in the standard ESP32 library.
  // We rely on disabling WiFi sleep for responsiveness.

  LOG_DBG("WEB", "[MEM] Free heap after WebServer allocation: %d bytes", ESP.getFreeHeap());

  // Add Access-Control-Allow-* headers to every response so web-based clients
  // and PWAs on other origins can use the HTTP API. Preflight OPTIONS requests
  // are answered in handleNotFound().
  server->enableCORS(true);

  // Setup routes
  LOG_DBG("WEB", "Setting up routes...");
  server->on("/", HTTP_GET, [this] { handleRoot(); });
  server->on("/files", HTTP_GET, [this] { handleFileList(); });
  server->on("/js/jszip.min.js", HTTP_GET, [this] { handleJszip(); });
  server->on("/js/epub-optimizer.js", HTTP_GET, [this] { handleEpubOptimizer(); });

  server->on("/api/status", HTTP_GET, [this] { handleStatus(); });
  server->on("/api/reading", HTTP_GET, [this] { handleReadingList(); });
  server->on("/api/fetch", HTTP_POST, [this] { handlePostFetch(); });
  server->on("/api/fetch/status", HTTP_GET, [this] { handleFetchStatus(); });
  server->on("/api/fetch/cancel", HTTP_POST, [this] { handleCancelFetch(); });
  server->on("/api/files", HTTP_GET, [this] { handleFileListData(); });
  server->on("/download", HTTP_GET, [this] { handleDownload(); });

  // Upload endpoint with special handling for multipart form data
  server->on("/upload", HTTP_POST, [this] { handleUploadPost(upload); }, [this] { handleUpload(upload); });

  server->on("/mkdir", HTTP_POST, [this] { handleCreateFolder(); });

  // Rename file endpoint
  server->on("/rename", HTTP_POST, [this] { handleRename(); });

  server->on("/move", HTTP_POST, [this] { handleMove(); });

  server->on("/delete", HTTP_POST, [this] { handleDelete(); });

  // Settings endpoints
  server->on("/settings", HTTP_GET, [this] { handleSettingsPage(); });
  server->on("/api/settings", HTTP_GET, [this] { handleGetSettings(); });
  server->on("/api/settings", HTTP_POST, [this] { handlePostSettings(); });
  server->on("/api/presets", HTTP_GET, [this] { handleGetPresets(); });
  server->on("/api/presets", HTTP_POST, [this] { handlePostPresets(); });

  // Font management endpoints
  server->on("/fonts", HTTP_GET, [this] { handleFontsPage(); });
  server->on("/api/fonts", HTTP_GET, [this] { handleFontList(); });
  server->on("/api/fonts/upload", HTTP_POST, [this] { handleFontUpload(); }, [this] { handleFontUploadData(); });
  server->on("/api/fonts/delete", HTTP_POST, [this] { handleFontDelete(); });

  // OPDS server endpoints
  server->on("/api/opds", HTTP_GET, [this] { handleGetOpdsServers(); });
  server->on("/api/opds", HTTP_POST, [this] { handlePostOpdsServer(); });
  server->on("/api/opds/delete", HTTP_POST, [this] { handleDeleteOpdsServer(); });

  // Wi-Fi credential endpoints
  server->on("/api/wifi", HTTP_GET, [this] { handleGetWifiNetworks(); });
  server->on("/api/wifi", HTTP_POST, [this] { handlePostWifiNetwork(); });
  server->on("/api/wifi/delete", HTTP_POST, [this] { handleDeleteWifiNetwork(); });

  server->onNotFound([this] { handleNotFound(); });
  LOG_DBG("WEB", "[MEM] Free heap after route setup: %d bytes", ESP.getFreeHeap());

  // WebDAV headers, plus If-None-Match so the static pages can answer conditional GETs with 304
  const char* collectedHeaders[] = {"Depth",      "Destination", "Overwrite",    "If",
                                    "Lock-Token", "Timeout",     "If-None-Match"};
  server->collectHeaders(collectedHeaders, 7);
  // Raw new: WebServer takes ownership and deletes the handler when it stops.
  auto* davHandler = new (std::nothrow) WebDAVHandler(*this);
  if (davHandler) {
    server->addHandler(davHandler);
  } else {
    LOG_ERR("WEB", "OOM: WebDAVHandler; WebDAV unavailable");
  }
  LOG_DBG("WEB", "WebDAV handler initialized");

  server->begin();

  // Start WebSocket server for fast binary uploads
  LOG_DBG("WEB", "Starting WebSocket server on port %d...", wsPort);
  wsServer = makeUniqueNoThrow<WebSocketsServer>(wsPort);
  if (!wsServer) {
    LOG_ERR("WEB", "OOM: WebSocketsServer; upload socket unavailable");
  } else {
    std::fill(std::begin(wsLastActivity), std::end(wsLastActivity), 0);
    wsInstance = const_cast<CrossPointWebServer*>(this);
    wsServer->begin();
    wsServer->onEvent(wsEventCallback);
  }
  LOG_DBG("WEB", "WebSocket server started");

  openDiscoverySocket();
  LOG_DBG("WEB", "Discovery UDP %s on port %d", discoverySocket >= 0 ? "enabled" : "failed", LOCAL_UDP_PORT);

  // Do not subscribe the serving task to the task watchdog. Arduino WebServer
  // permits five-second client and ACK waits, which can consume the entire
  // default watchdog window on a weak connection. The interrupt watchdog still
  // catches hard CPU lockups, matching the rest of the application lifecycle.

  running = true;
  const unsigned long now = millis();
  lastRequestAt = now;
  powerSave.reset(now);

  LOG_DBG("WEB", "Web server started on port %d", port);
  // Show the correct IP based on network mode
  const String ipAddr = apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
  LOG_DBG("WEB", "Access at http://%s/", ipAddr.c_str());
  LOG_DBG("WEB", "WebSocket at ws://%s:%d/", ipAddr.c_str(), wsPort);
  LOG_DBG("WEB", "[MEM] Free heap after server.begin(): %d bytes", ESP.getFreeHeap());
}

namespace {

/**
 * CRC32 over the first `length` bytes of `path`.
 *
 * This is what makes a resume safe. The only thing tying a partial file to the
 * upload now starting is its name and its length, and two different files can
 * share both; appending to the wrong one would produce a book that is a
 * convincing size and silently broken inside. So the browser is told what the
 * bytes already on the card hash to, and it resumes only if its own first bytes
 * hash the same.
 */
bool crc32OfFilePrefix(const String& path, const size_t length, uint32_t& outCrc) {
  HalFile file;
  if (!Storage.openFileForRead("WS", path, file) || !file.isOpen()) return false;

  constexpr size_t READ_BYTES = 2048;
  auto buffer = makeUniqueNoThrow<uint8_t[]>(READ_BYTES);
  if (!buffer) {
    LOG_ERR("WS", "OOM: %u bytes", (unsigned)READ_BYTES);
    return false;
  }

  uint32_t crc = 0xFFFFFFFFu;
  size_t remaining = length;
  while (remaining > 0) {
    const size_t want = remaining < READ_BYTES ? remaining : READ_BYTES;
    const int read = file.read(buffer.get(), want);
    if (read <= 0) return false;
    crc = freeink::nearby::crc32Update(crc, buffer.get(), static_cast<size_t>(read));
    remaining -= static_cast<size_t>(read);
    // Several megabytes off an SD card takes seconds; the watchdog is fed on the
    // way through rather than after.
    resetTaskWatchdogIfSubscribed();
  }
  outCrc = crc ^ 0xFFFFFFFFu;
  return true;
}

// Create every missing directory along a validated absolute upload dir path.
// Rolls back newly created empty directories if a deeper segment fails or hits a regular file.
bool ensureUploadDirectory(const std::string& dirPath) {
  if (dirPath.empty() || dirPath == "/") return true;
  if (Storage.exists(dirPath.c_str())) {
    HalFile existing = Storage.open(dirPath.c_str());
    return existing && existing.isDirectory();
  }

  std::vector<std::string> created;
  created.reserve(4);
  size_t pos = 1;
  while (pos <= dirPath.size()) {
    const size_t slash = dirPath.find('/', pos);
    const size_t end = (slash == std::string::npos) ? dirPath.size() : slash;
    const std::string prefix = dirPath.substr(0, end);
    resetTaskWatchdogIfSubscribed();
    if (Storage.exists(prefix.c_str())) {
      HalFile existing = Storage.open(prefix.c_str());
      if (!existing || !existing.isDirectory()) {
        for (auto it = created.rbegin(); it != created.rend(); ++it) Storage.rmdir(it->c_str());
        return false;
      }
    } else {
      if (!Storage.mkdir(prefix.c_str(), false)) {
        for (auto it = created.rbegin(); it != created.rend(); ++it) Storage.rmdir(it->c_str());
        return false;
      }
      created.push_back(prefix);
    }
    if (slash == std::string::npos) break;
    pos = slash + 1;
  }
  return true;
}

}  // namespace

void CrossPointWebServer::abortWsUpload(const char* tag, const bool keepPartial, const char* reason) {
  LOG_DBG(tag, "Upload stopped at %u of %u bytes: %s", static_cast<unsigned>(wsUploadReceived),
          static_cast<unsigned>(wsUploadSize), reason);
  // Explicit close() required: file-scope global persists beyond function scope
  wsUploadFile.close();
  if (keepPartial) {
    LOG_DBG(tag, "Kept the partial upload for a later resume: %s", wsUploadPartialPath.c_str());
  } else if (!wsUploadPartialPath.isEmpty()) {
    if (Storage.remove(wsUploadPartialPath.c_str())) {
      LOG_DBG(tag, "Deleted incomplete upload: %s", wsUploadPartialPath.c_str());
    } else {
      LOG_DBG(tag, "Failed to delete incomplete upload: %s", wsUploadPartialPath.c_str());
    }
  }
  wsUploadInProgress = false;
  wsUploadAwaitingSeek = false;
  wsUploadResumeOffered = 0;
  wsUploadClientNum = 255;
  wsLastProgressSent = 0;
}

void CrossPointWebServer::stop() {
  if (!running || !server) {
    LOG_DBG("WEB", "stop() called but already stopped (running=%d, server=%p)", running, server.get());
    return;
  }

  LOG_DBG("WEB", "STOP INITIATED - setting running=false first");
  running = false;  // Set this FIRST to prevent handleClient from using server
  powerSave.reset(0);

  LOG_DBG("WEB", "[MEM] Free heap before stop: %d bytes", ESP.getFreeHeap());

  // Close any in-progress WebSocket upload. The partial stays on the card: the
  // radio going away is exactly the interruption resume exists for.
  if (wsUploadInProgress) {
    abortWsUpload("WEB", true, "server stopped");
  }

  if (wsServer) {
    LOG_DBG("WEB", "Stopping WebSocket server...");
    wsServer->close();
    wsServer.reset();
    wsInstance = nullptr;
    LOG_DBG("WEB", "WebSocket server stopped");
  }

  // A job queued but not yet started would otherwise run against a server that
  // is gone, into a directory that may no longer be the one the user meant.
  if (fetch.state == FetchStatus::State::Queued) fetch.state = FetchStatus::State::Idle;
  fetchCancelRequested = fetch.state == FetchStatus::State::Running;

  closeDiscoverySocket();

  // Brief delay to allow any in-flight handleClient() calls to complete
  delay(20);

  server->stop();
  LOG_DBG("WEB", "[MEM] Free heap after server->stop(): %d bytes", ESP.getFreeHeap());

  // Brief delay before deletion
  delay(10);

  server.reset();
  LOG_DBG("WEB", "Web server stopped and deleted");
  LOG_DBG("WEB", "[MEM] Free heap after delete server: %d bytes", ESP.getFreeHeap());

  LOG_DBG("WEB", "[MEM] Free heap final: %d bytes", ESP.getFreeHeap());
}

void CrossPointWebServer::handleClient() {
  static unsigned long lastDebugPrint = 0;

  // Check running flag FIRST before accessing server
  if (!running) {
    return;
  }

  // Double-check server pointer is valid
  if (!server) {
    LOG_DBG("WEB", "WARNING: handleClient called with null server!");
    return;
  }

  // Print debug every 10 seconds to confirm handleClient is being called
  if (millis() - lastDebugPrint > 10000) {
    LOG_DBG("WEB", "handleClient active, server running on port %d", port);
    lastDebugPrint = millis();
  }

  server->handleClient();

  if (wsServer) {
    wsServer->loop();
    ws_idle::closeIdleClients(*wsServer, wsLastActivity, WEBSOCKETS_SERVER_CLIENT_MAX, millis());
  }
  answerDiscovery();

  // Last, so the transfer starts from a serviced server rather than from the
  // middle of a request: runQueuedFetch() pumps the server itself while it runs.
  if (fetch.state == FetchStatus::State::Queued) {
    runQueuedFetch();
  }

  if (powerSave.shouldEnterModemSleep(millis(), apMode, wsUploadInProgress || fetchActive())) {
    WiFi.setSleep(WIFI_PS_MIN_MODEM);
    LOG_INF("WEB", "Server idle %lu s; Wi-Fi power save -> WIFI_PS_MIN_MODEM",
            static_cast<unsigned long>(web_power_save::IDLE_BEFORE_MODEM_SLEEP_MS / 1000UL));
  }
}

void CrossPointWebServer::noteActivity() const {
  const unsigned long now = millis();
  lastRequestAt = now;
  if (powerSave.noteActivity(now)) {
    WiFi.setSleep(WIFI_PS_NONE);
    LOG_INF("WEB", "Traffic resumed; Wi-Fi power save -> WIFI_PS_NONE");
  }
}

// Discovery uses a plain socket: NetworkUDP keeps a 1,460-byte send buffer
// while it is open, for a reply of a few dozen bytes.
void CrossPointWebServer::openDiscoverySocket() {
  if (discoverySocket >= 0) return;
  const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) return;
  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(LOCAL_UDP_PORT);
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
      fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK) < 0) {
    close(fd);
    return;
  }
  discoverySocket = fd;
}

void CrossPointWebServer::closeDiscoverySocket() {
  if (discoverySocket < 0) return;
  close(discoverySocket);
  discoverySocket = -1;
}

// Answers a "hello" broadcast with the device name and WebSocket port.
void CrossPointWebServer::answerDiscovery() {
  if (discoverySocket < 0) return;
  char buffer[16];
  sockaddr_in from = {};
  socklen_t fromLen = sizeof(from);
  const int len =
      recvfrom(discoverySocket, buffer, sizeof(buffer) - 1, 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
  if (len <= 0) return;
  buffer[len] = '\0';
  if (strcmp(buffer, "hello") != 0) return;
  noteActivity();
  const char* hostname = WiFi.getHostname();
  char message[96];
  const int messageLen = snprintf(message, sizeof(message), "crosspoint (on %s);%u",
                                  hostname && hostname[0] ? hostname : "crosspoint", static_cast<unsigned>(wsPort));
  if (messageLen <= 0) return;
  sendto(discoverySocket, message, std::min(static_cast<size_t>(messageLen), sizeof(message) - 1), 0,
         reinterpret_cast<sockaddr*>(&from), fromLen);
}

bool CrossPointWebServer::recentlyActive() const {
  // A browser tab left open polls status, which counts: someone is looking at it.
  constexpr unsigned long REQUEST_HOLD_MS = 10000;
  return running && (wsUploadInProgress || fetch.state == FetchStatus::State::Running ||
                     millis() - lastRequestAt < REQUEST_HOLD_MS);
}

CrossPointWebServer::WsUploadStatus CrossPointWebServer::getWsUploadStatus() const {
  WsUploadStatus status;
  status.inProgress = wsUploadInProgress;
  status.received = wsUploadReceived;
  status.total = wsUploadSize;
  status.filename = wsUploadFileName.c_str();
  status.lastCompleteName = wsLastCompleteName.c_str();
  status.lastCompleteSize = wsLastCompleteSize;
  status.lastCompleteAt = wsLastCompleteAt;
  return status;
}

// no-cache lets the browser keep the page but makes it revalidate first, which is what
// turns repeat visits into a 304 instead of a full download.
static void sendStaticContent(WebServer* server, const char* data, size_t len, const char* etag,
                              const char* contentType) {
  server->sendHeader("ETag", etag);
  server->sendHeader("Cache-Control", "no-cache");
  if (server->header("If-None-Match") == etag) {
    server->send(304);
    return;
  }
  server->sendHeader("Content-Encoding", "gzip");
  server->send_P(200, contentType, data, len);
}

void CrossPointWebServer::handleRoot() const {
  sendStaticContent(server.get(), HomePageHtml, sizeof(HomePageHtml), HomePageHtmlETag, "text/html");
  LOG_DBG("WEB", "Served root page");
}

void CrossPointWebServer::handleJszip() const {
  sendStaticContent(server.get(), jszip_minJs, jszip_minJsCompressedSize, jszip_minJsETag, "application/javascript");
  LOG_DBG("WEB", "Served jszip.min.js");
}

void CrossPointWebServer::handleEpubOptimizer() const {
  sendStaticContent(server.get(), epub_optimizerJs, epub_optimizerJsCompressedSize, epub_optimizerJsETag,
                    "application/javascript");
  LOG_DBG("WEB", "Served epub-optimizer.js");
}

void CrossPointWebServer::handleNotFound() const {
  // CORS preflight: routes are registered per-method, so OPTIONS requests land
  // here. The Access-Control-Allow-* headers are added by enableCORS().
  if (server->method() == HTTP_OPTIONS) {
    server->send(204, "text/plain", "");
    return;
  }

  // in AP mode, redirect unmatched browser/captive-portal requests to "/" so the OS auto-opens the browser
  // API requests (/api/*) still return 404 so XHR errors surface correctly
  // see https://en.wikipedia.org/wiki/Captive_portal#Detection
  if (apMode && !server->uri().startsWith("/api/")) {
    server->sendHeader("Location", "/", true);
    server->send(302, "text/plain", "");
    return;
  }

  String message = "404 Not Found\n\n";
  message += "URI: " + server->uri() + "\n";
  server->send(404, "text/plain", message);
}

// A new file reached its final name, by any of the four ways in: multipart and
// WebSocket upload, URL fetch (WebDAV has its own overwrite-aware copy). Every
// one refuses to overwrite, so the file is always new. A stale cache for the path
// would render the new book from the old book's data, and a wallpaper appends its
// index record here so it jumps the rotation queue without a folder walk at the
// next boot. Handlers run on the main task (handleClient is pumped from the
// activity loop), so the persisted index patch is safe.
static void onFileLanded(const char* path) {
  clearBookCache(path);
  crosspoint::sleep::windex::noteCreated(path);
}

// Books the reader has open, newest first. Read-only: the web pages show what
// is in progress and link to the file, they never write reading state back.
// Entries without a progress figure (added but never opened) are left out.
namespace {
const char* describeDownloadError(const HttpDownloader::DownloadError error) {
  switch (error) {
    case HttpDownloader::HTTP_ERROR:
      return "The server could not be reached, or refused the request";
    case HttpDownloader::FILE_ERROR:
      return "The file could not be written to the SD card";
    case HttpDownloader::ABORTED:
      return "The download was stopped before it finished";
    case HttpDownloader::NO_CONNECTION:
      return "Could not connect to the server (check Wi-Fi and the address)";
    case HttpDownloader::SERVER_ERROR:
      return "The server refused the request or the file is not there";
    case HttpDownloader::INCOMPLETE:
      return "The connection dropped before the whole file arrived";
    default:
      return "The download failed";
  }
}
}  // namespace

// Queue a download. The request returns as soon as the job is accepted; the
// browser follows it through /api/fetch/status.
void CrossPointWebServer::handlePostFetch() {
  if (fetchActive()) {
    server->send(409, "text/plain", "A download is already in progress");
    return;
  }
  if (wsUploadInProgress) {
    server->send(409, "text/plain", "An upload is already in progress");
    return;
  }
  if (!server->hasArg("url")) {
    server->send(400, "text/plain", "Missing url");
    return;
  }

  String url = server->arg("url");
  url.trim();
  if (!fetch_url::isSupportedUrl(url.c_str())) {
    server->send(400, "text/plain", "Only http:// and https:// addresses can be fetched");
    return;
  }

  const String directory = normalizeWebPath(server->hasArg("path") ? server->arg("path") : String("/"));
  const std::string filename = fetch_url::filenameFromUrl(url.c_str());
  if (WebDAVHandler::isProtectedPath(directory) || WebDAVHandler::isProtectedPath(String(filename.c_str()))) {
    server->send(403, "text/plain", "Cannot write to a protected name");
    return;
  }

  const std::string destPath = fetch_url::destinationPath(directory.c_str(), filename);
  if (Storage.exists(destPath.c_str())) {
    server->send(409, "text/plain", "A file called " + String(filename.c_str()) + " is already there");
    return;
  }

  fetch = FetchStatus{};
  fetch.url = url.c_str();
  fetch.filename = filename;
  fetch.destPath = destPath;
  fetch.state = FetchStatus::State::Queued;

  LOG_DBG("WEB", "Fetch queued: %s -> %s", fetch.url.c_str(), destPath.c_str());

  JsonDocument doc;
  doc["filename"] = filename;
  doc["path"] = destPath;
  String response;
  serializeJson(doc, response);
  server->send(202, "application/json", response);
}

void CrossPointWebServer::handleFetchStatus() const {
  JsonDocument doc;
  switch (fetch.state) {
    case FetchStatus::State::Idle:
      doc["state"] = "idle";
      break;
    case FetchStatus::State::Queued:
    case FetchStatus::State::Running:
      doc["state"] = "running";
      break;
    case FetchStatus::State::Done:
      doc["state"] = "done";
      break;
    case FetchStatus::State::Failed:
      doc["state"] = "failed";
      break;
  }
  doc["filename"] = fetch.filename;
  doc["path"] = fetch.destPath;
  doc["received"] = fetch.received;
  doc["total"] = fetch.total;
  doc["error"] = fetch.error;

  String response;
  serializeJson(doc, response);
  server->send(200, "application/json", response);
}

// Called from the download's progress callback. The transfer runs on the same
// task as the server, so without this the pages would freeze for the length of
// the download; with it, status polling and the file list keep answering.
// A fetch started here is refused by handlePostFetch (the job is Running), so
// this cannot recurse into another download.
bool CrossPointWebServer::dropUploadIfCancelled() const {
  if (!cancelPoll || !cancelPoll()) return false;
  uploadCancelled = true;
  server->client().stop();
  return true;
}

void CrossPointWebServer::pumpDuringFetch() {
  constexpr unsigned long PUMP_INTERVAL_MS = 150;
  const unsigned long now = millis();
  if (now - lastFetchPumpAt < PUMP_INTERVAL_MS) return;
  lastFetchPumpAt = now;

  resetTaskWatchdogIfSubscribed();
  if (cancelPoll && cancelPoll()) fetchCancelRequested = true;
  if (server) server->handleClient();
  if (wsServer) wsServer->loop();
}

bool CrossPointWebServer::conflictsWithActiveFetch(const String& path) const {
  if (!fetchActive()) return false;
  const std::string target(path.c_str());
  if (fetch.destPath == target || FsHelpers::partialPathFor(fetch.destPath) == target) return true;
  // A parent folder counts: removing or moving it takes the open file with it.
  return fetch.destPath.rfind(target + "/", 0) == 0;
}

void CrossPointWebServer::handleCancelFetch() {
  if (!fetchActive()) {
    server->send(409, "text/plain", "No download is in progress");
    return;
  }
  fetchCancelRequested = true;
  server->send(200, "text/plain", "Cancelling");
}

// Rename a finished download to the name the server offered in its
// Content-Disposition header. Only a name the URL could not supply is worth the
// rename, and never over a file that is already there, so a failure here leaves
// the URL-derived name in place rather than losing the download.
void CrossPointWebServer::applyServerFilename(const std::string& contentDisposition) {
  if (contentDisposition.empty()) return;

  // Only when the URL itself named nothing. A link that ends in "Dune.epub"
  // already carries the better name; servers routinely answer those with an
  // internal one ("tmp1234"), which would cost the extension.
  if (fetch.filename != fetch_url::DEFAULT_FILENAME) return;

  const std::string offered = fetch_url::filenameFromContentDisposition(contentDisposition);
  if (offered.empty() || offered == fetch.filename) return;
  if (WebDAVHandler::isProtectedPath(String(offered.c_str()))) return;

  const std::string directory = fetch.destPath.substr(0, fetch.destPath.find_last_of('/'));
  const std::string offeredPath = fetch_url::destinationPath(directory, offered);
  if (Storage.exists(offeredPath.c_str())) return;

  if (!Storage.rename(fetch.destPath.c_str(), offeredPath.c_str())) {
    LOG_ERR("WEB", "Could not rename %s to %s", fetch.destPath.c_str(), offeredPath.c_str());
    return;
  }
  fetch.filename = offered;
  fetch.destPath = offeredPath;
}

void CrossPointWebServer::runQueuedFetch() {
  fetchCancelRequested = false;
  fetch.state = FetchStatus::State::Running;
  lastFetchPumpAt = millis();

  // A link like ".../download?id=8123" names nothing, so ask for the header the
  // server may send instead and use it once the bytes are safely on the card.
  std::string contentDisposition;
  // Written under .part and renamed when whole, like every upload: a reset
  // mid-download otherwise leaves a cut book under its real name, and
  // handlePostFetch then refuses the retry because the name is taken.
  const std::string partPath = FsHelpers::partialPathFor(fetch.destPath);
  auto result = HttpDownloader::downloadToFile(
      fetch.url, partPath,
      [this](const size_t downloaded, const size_t total) {
        fetch.received = downloaded;
        fetch.total = total;
        pumpDuringFetch();
      },
      &fetchCancelRequested, "", "", false, &contentDisposition);
  if (result == HttpDownloader::OK && !Storage.rename(partPath.c_str(), fetch.destPath.c_str())) {
    LOG_ERR("WEB", "Could not rename %s to %s", partPath.c_str(), fetch.destPath.c_str());
    Storage.remove(partPath.c_str());
    result = HttpDownloader::FILE_ERROR;
  }

  if (result == HttpDownloader::OK) {
    applyServerFilename(contentDisposition);
    onFileLanded(fetch.destPath.c_str());
    fetch.state = FetchStatus::State::Done;
    LOG_DBG("WEB", "Fetch complete: %s (%u bytes)", fetch.destPath.c_str(), static_cast<unsigned>(fetch.received));
  } else {
    fetch.state = FetchStatus::State::Failed;
    fetch.error = describeDownloadError(result);
    // downloadToFile has already removed the partial (no resume here).
    LOG_ERR("WEB", "Fetch failed: %s (%s)", fetch.url.c_str(), fetch.error.c_str());
  }
}

void CrossPointWebServer::handleReadingList() const {
  JsonDocument doc;
  const JsonArray books = doc["books"].to<JsonArray>();

  for (const auto& book : RECENT_BOOKS.getBooks()) {
    if (book.progressPercent < 0) continue;
    // A book whose file was removed from the card would render as a dead
    // download link.
    if (RecentBooksStore::isMissing(book)) continue;
    const JsonObject entry = books.add<JsonObject>();
    entry["path"] = book.path;
    entry["title"] = book.title;
    entry["author"] = book.author;
    entry["progress"] = book.progressPercent;
  }

  String response;
  serializeJson(doc, response);
  server->send(200, "application/json", response);
}

void CrossPointWebServer::handleStatus() const {
  // Get correct IP based on AP vs STA mode
  const String ipAddr = apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();

  JsonDocument doc;
  doc["version"] = CROSSPOINT_VERSION;
  doc["ip"] = ipAddr;
  doc["mode"] = apMode ? "AP" : "STA";
  doc["rssi"] = apMode ? 0 : WiFi.RSSI();
  doc["freeHeap"] = ESP.getFreeHeap();
  doc["uptime"] = millis() / 1000;
  doc["device"] = deviceName(deviceProfileFromHardware());
  doc["battery"] = powerManager.getBatteryPercentage();

  // Card figures for the home page and the file manager header, so remaining
  // space is visible before sending a large file. sdUsedBytes() is served from
  // SDCardManager's cache, so polling status does not walk the FAT.
  const uint64_t sdTotal = Storage.sdTotalBytes();
  doc["sdTotal"] = sdTotal;
  doc["sdFree"] = sdTotal > 0 ? sdTotal - Storage.sdUsedBytes() : 0;

  char snBuf[33] = {0};
  bool valid = false;
#if !CONFIG_IDF_TARGET_ESP32
  // Classic ESP32's efuse table has no USER_DATA block (C3/S3 only)
  if (esp_efuse_read_field_blob(ESP_EFUSE_USER_DATA, snBuf, 256) == ESP_OK) {
    valid = snBuf[0] != '\0' && snBuf[0] != (char)0xFF;
    for (int i = 0; i < 32 && snBuf[i] != '\0'; i++) {
      if (!std::isprint(static_cast<unsigned char>(snBuf[i]))) {
        valid = false;
        break;
      }
    }
  }
#endif

  if (valid) {
    doc["serial"] = snBuf;
  } else {
    doc["serial"] = "Not found";
  }

  String response;
  serializeJson(doc, response);
  server->send(200, "application/json", response);
}

void CrossPointWebServer::scanFiles(const char* path, const std::function<void(FileInfo)>& callback) const {
  HalFile root = Storage.open(path);
  if (!root) {
    LOG_DBG("WEB", "Failed to open directory: %s", path);
    return;
  }

  if (!root.isDirectory()) {
    LOG_DBG("WEB", "Not a directory: %s", path);
    root.close();
    return;
  }

  LOG_DBG("WEB", "Scanning files in: %s", path);

  HalFile file = root.openNextFile();
  char name[500];
  while (file) {
    file.getName(name, sizeof(name));
    auto fileName = String(name);

    // Dot names show only when the reader opted in; system folders never do.
    const bool hiddenName = protected_paths::isProtectedName(std::string_view{fileName.c_str(), fileName.length()}) &&
                            !(SETTINGS.showHiddenFiles && fileName.startsWith("."));
    const bool shouldHide = hiddenName || protected_paths::isProtectedFile(std::string(path) + "/" + name);

    if (!shouldHide) {
      FileInfo info;
      info.name = fileName;
      info.isDirectory = file.isDirectory();

      if (info.isDirectory) {
        info.size = 0;
        info.isEpub = false;
      } else {
        info.size = file.size();
        info.isEpub = isEpubFile(info.name);
      }

      callback(info);
    }

    file.close();
    yield();                          // Yield to allow WiFi and other tasks to process during long scans
    resetTaskWatchdogIfSubscribed();  // Reset watchdog to prevent timeout on large directories
    file = root.openNextFile();
  }
  root.close();
}

bool CrossPointWebServer::isEpubFile(const String& filename) const { return FsHelpers::hasEpubExtension(filename); }

void CrossPointWebServer::handleFileList() const {
  sendStaticContent(server.get(), FilesPageHtml, sizeof(FilesPageHtml), FilesPageHtmlETag, "text/html");
}

void CrossPointWebServer::handleFileListData() const {
  // Get current path from query string (default to root)
  String currentPath = "/";
  if (server->hasArg("path")) {
    currentPath = normalizeWebPath(server->arg("path"));
  }
  if (!SETTINGS.showHiddenFiles && WebDAVHandler::isProtectedPath(currentPath)) {
    server->send(403, "text/plain", "Cannot access protected items");
    return;
  }

  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");

  // One TCP segment's worth of entries per write. The old code called sendContent()
  // twice per file, and every call is its own chunked-encoding chunk and its own TCP
  // write: a folder of 6000 images meant about 12000 writes, which took long enough
  // that the browser gave up before the listing arrived.
  //
  // Heap, not stack: this runs on the web-server task, and 1.4 KB is a lot to add to
  // it. The allocation is fallible, and failing it just falls back to the old
  // per-entry path rather than dropping the listing.
  constexpr size_t BATCH_CAPACITY = 1400;
  auto batch = makeUniqueNoThrow<char[]>(BATCH_CAPACITY);
  size_t batchLen = 0;
  const auto flushBatch = [&] {
    if (batchLen == 0) return;
    server->sendContent(batch.get(), batchLen);
    batchLen = 0;
  };

  char output[512];
  constexpr size_t outputSize = sizeof(output);
  bool seenFirst = false;
  JsonDocument doc;

  if (batch) {
    batch[batchLen++] = '[';
  } else {
    LOG_ERR("WEB", "OOM: file list batch buffer; falling back to per-entry sends");
    server->sendContent("[");
  }

  scanFiles(currentPath.c_str(), [&](const FileInfo& info) {
    doc.clear();
    doc["name"] = info.name;
    doc["size"] = info.size;
    doc["isDirectory"] = info.isDirectory;
    doc["isEpub"] = info.isEpub;

    const size_t written = serializeJson(doc, output, outputSize);
    if (written >= outputSize) {
      // JSON output truncated; skip this entry to avoid sending malformed JSON
      LOG_DBG("WEB", "Skipping file entry with oversized JSON for name: %s", info.name.c_str());
      return;
    }

    const size_t required = written + (seenFirst ? 1 : 0);
    if (batch) {
      if (batchLen + required > BATCH_CAPACITY) flushBatch();
      if (seenFirst) batch[batchLen++] = ',';
      memcpy(batch.get() + batchLen, output, written);
      batchLen += written;
    } else {
      if (seenFirst) server->sendContent(",");
      server->sendContent(output);
    }
    seenFirst = true;
  });

  if (batch) {
    if (batchLen + 1 > BATCH_CAPACITY) flushBatch();
    batch[batchLen++] = ']';
    flushBatch();
  } else {
    server->sendContent("]");
  }
  // End of streamed response, empty chunk to signal client
  server->sendContent("");
  LOG_DBG("WEB", "Served file listing page for path: %s", currentPath.c_str());
}

void CrossPointWebServer::handleDownload() const {
  if (!server->hasArg("path")) {
    server->send(400, "text/plain", "Missing path");
    return;
  }

  String itemPath = normalizeWebPath(server->arg("path"));
  if (itemPath.isEmpty() || itemPath == "/") {
    server->send(400, "text/plain", "Invalid path");
    return;
  }

  // Every segment, not just the name: /.crosspoint holds the stored passwords.
  if (WebDAVHandler::isProtectedPath(itemPath)) {
    server->send(403, "text/plain", "Cannot access protected items");
    return;
  }

  if (!Storage.exists(itemPath.c_str())) {
    server->send(404, "text/plain", "Item not found");
    return;
  }

  HalFile file = Storage.open(itemPath.c_str());
  if (!file) {
    server->send(500, "text/plain", "Failed to open file");
    return;
  }
  if (file.isDirectory()) {
    file.close();
    server->send(400, "text/plain", "Path is a directory");
    return;
  }

  String contentType = "application/octet-stream";
  if (isEpubFile(itemPath)) {
    contentType = "application/epub+zip";
  }

  char nameBuf[128] = {0};
  String filename = "download";
  if (file.getName(nameBuf, sizeof(nameBuf))) {
    filename = nameBuf;
  }

  server->setContentLength(file.size());
  server->sendHeader("Content-Disposition", "attachment; filename=\"" + filename + "\"");
  server->send(200, contentType.c_str(), "");

  NetworkClient client = server->client();
  const size_t chunkSize = 4096;
  // Heap, not stack: 4 KB is far past the 256-byte local limit on the loop task.
  auto chunk = makeUniqueNoThrow<uint8_t[]>(chunkSize);
  if (!chunk) {
    LOG_ERR("WEB", "OOM: %u byte download buffer", static_cast<unsigned>(chunkSize));
    client.clear();
    return;
  }
  uint8_t* buffer = chunk.get();

  bool downloadOk = true;
  while (downloadOk && file.available()) {
    int result = file.read(buffer, chunkSize);
    if (result <= 0) break;
    size_t bytesRead = static_cast<size_t>(result);
    size_t totalWritten = 0;
    while (totalWritten < bytesRead) {
      resetTaskWatchdogIfSubscribed();
      size_t wrote = client.write(buffer + totalWritten, bytesRead - totalWritten);
      if (wrote == 0) {
        downloadOk = false;
        break;
      }
      totalWritten += wrote;
    }
  }
  client.clear();
  file.close();
}

// Diagnostic counters for upload performance analysis
static unsigned long uploadStartTime = 0;
static unsigned long totalWriteTime = 0;
static size_t writeCount = 0;

static bool flushUploadBuffer(CrossPointWebServer::UploadState& state) {
  if (state.bufferPos > 0 && state.file) {
    resetTaskWatchdogIfSubscribed();  // Reset watchdog before potentially slow SD write
    const unsigned long writeStart = millis();
    const size_t written = state.file.write(state.buffer.data(), state.bufferPos);
    totalWriteTime += millis() - writeStart;
    writeCount++;
    resetTaskWatchdogIfSubscribed();  // Reset watchdog after SD write

    if (written != state.bufferPos) {
      LOG_DBG("WEB", "[UPLOAD] Buffer flush failed: expected %d, wrote %d", state.bufferPos, written);
      state.bufferPos = 0;
      return false;
    }
    state.bufferPos = 0;
  }
  return true;
}

void CrossPointWebServer::handleUpload(UploadState& state) const {
  static size_t lastLoggedSize = 0;

  // Reset watchdog at start of every upload callback - HTTP parsing can be slow
  resetTaskWatchdogIfSubscribed();

  // Safety check: ensure server is still valid
  if (!running || !server) {
    LOG_DBG("WEB", "[UPLOAD] ERROR: handleUpload called but server not running!");
    return;
  }

  const HTTPUpload& upload = server->upload();

  if (upload.status == UPLOAD_FILE_START) {
    // Reset watchdog - this is the critical 1% crash point
    resetTaskWatchdogIfSubscribed();
    noteActivity();  // the body arrives before the middleware runs: wake the radio now

    // Clean up any leftover handle from a previous interrupted transfer.
    if (state.file) {
      state.file.close();
      if (!state.partialPath.isEmpty()) Storage.remove(state.partialPath.c_str());
    }

    state.fileName = upload.filename;
    state.size = 0;
    state.expectedSize = 0;
    state.hasExpectedSize = false;
    state.success = false;
    state.error = "";
    uploadStartTime = millis();
    lastLoggedSize = 0;
    state.bufferPos = 0;
    totalWriteTime = 0;
    writeCount = 0;

    // Get upload path from query parameter (defaults to root if not specified)
    // Note: We use query parameter instead of form data because multipart form
    // fields aren't available until after file upload completes
    const String rawPath = server->hasArg("path") ? server->arg("path") : String("/");
    const auto target =
        upload_path::resolveUploadTarget(std::string_view{rawPath.c_str(), rawPath.length()},
                                         std::string_view{state.fileName.c_str(), state.fileName.length()});
    if (target.status != upload_path::Status::Ok) {
      state.error = upload_path::errorMessage(target.status);
      LOG_DBG("WEB", "[UPLOAD] Rejected path '%s' / file '%s': %s", rawPath.c_str(), state.fileName.c_str(),
              state.error.c_str());
      return;
    }

    if (server->hasArg("size")) {
      const String sizeArg = server->arg("size");
      if (!upload_path::parseExpectedSize(std::string_view{sizeArg.c_str(), sizeArg.length()}, state.expectedSize)) {
        state.error = "Invalid file size";
        LOG_DBG("WEB", "[UPLOAD] Rejected invalid size arg: %s", sizeArg.c_str());
        return;
      }
      state.hasExpectedSize = true;
    }

    state.path = target.dir.c_str();
    state.finalPath = target.finalPath.c_str();
    state.partialPath = target.partialPath.c_str();

    LOG_DBG("WEB", "[UPLOAD] START: %s to path: %s", state.fileName.c_str(), state.path.c_str());
    LOG_DBG("WEB", "[UPLOAD] Free heap: %d bytes", ESP.getFreeHeap());

    // Check if file already exists - SD operations can be slow
    resetTaskWatchdogIfSubscribed();
    if (Storage.exists(state.finalPath.c_str())) {
      state.error = "File already exists: " + state.fileName;
      LOG_DBG("WEB", "[UPLOAD] Collision: %s", state.finalPath.c_str());
      return;
    }

    if (!ensureUploadDirectory(target.dir)) {
      state.error = "Failed to create folder on SD card";
      LOG_ERR("WEB", "[UPLOAD] Failed to create folder: %s", target.dir.c_str());
      return;
    }

    // Open file for writing - this can be slow due to FAT cluster allocation
    resetTaskWatchdogIfSubscribed();
    if (!Storage.openFileForWrite("WEB", state.partialPath, state.file)) {
      state.error = "Failed to create file on SD card";
      LOG_DBG("WEB", "[UPLOAD] FAILED to create file: %s", state.partialPath.c_str());
      return;
    }
    resetTaskWatchdogIfSubscribed();

    LOG_DBG("WEB", "[UPLOAD] File created successfully: %s", state.partialPath.c_str());
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (dropUploadIfCancelled()) {
      state.bufferPos = 0;
      if (state.file) {
        state.file.close();
        Storage.remove(state.partialPath.c_str());
      }
      state.error = "Upload cancelled on the device";
      return;
    }
    if (state.file && state.error.isEmpty()) {
      if (state.hasExpectedSize &&
          (upload.currentSize > state.expectedSize || state.size > state.expectedSize - upload.currentSize)) {
        state.bufferPos = 0;
        state.file.close();
        Storage.remove(state.partialPath.c_str());
        state.error = "Upload size mismatch";
        LOG_ERR("WEB", "[UPLOAD] Overflow: got > %u bytes for %s", static_cast<unsigned>(state.expectedSize),
                state.finalPath.c_str());
        return;
      }
      // Buffer incoming data and flush when buffer is full
      // This reduces SD card write operations and improves throughput
      const uint8_t* data = upload.buf;
      size_t remaining = upload.currentSize;

      while (remaining > 0) {
        const size_t space = UploadState::UPLOAD_BUFFER_SIZE - state.bufferPos;
        const size_t toCopy = (remaining < space) ? remaining : space;

        memcpy(state.buffer.data() + state.bufferPos, data, toCopy);
        state.bufferPos += toCopy;
        data += toCopy;
        remaining -= toCopy;

        // Flush buffer when full
        if (state.bufferPos >= UploadState::UPLOAD_BUFFER_SIZE) {
          if (!flushUploadBuffer(state)) {
            state.error = "Failed to write to SD card - disk may be full";
            state.file.close();
            Storage.remove(state.partialPath.c_str());
            return;
          }
        }
      }

      state.size += upload.currentSize;

      if (state.size - lastLoggedSize >= 102400) {
        const unsigned long elapsed = millis() - uploadStartTime;
        const float kbps = (elapsed > 0) ? (state.size / 1024.0) / (elapsed / 1000.0) : 0;
        LOG_DBG("WEB", "[UPLOAD] %d bytes (%.1f KB), %.1f KB/s, %d writes", state.size, state.size / 1024.0, kbps,
                writeCount);
        lastLoggedSize = state.size;
      }
    }
  } else if (upload.status == UPLOAD_FILE_END) {
    if (state.file) {
      // Flush any remaining buffered data
      if (!flushUploadBuffer(state)) {
        state.error = "Failed to write final data to SD card";
      }
      state.file.close();

      if (state.error.isEmpty() && state.hasExpectedSize && state.size != state.expectedSize) {
        state.error = "Incomplete upload";
        LOG_ERR("WEB", "[UPLOAD] Truncated upload: %u of %u bytes for %s", static_cast<unsigned>(state.size),
                static_cast<unsigned>(state.expectedSize), state.finalPath.c_str());
      }

      // The real name is taken only with every byte written: until here the file
      // browser and the library never saw it.
      if (!state.error.isEmpty()) {
        Storage.remove(state.partialPath.c_str());
      } else if (!Storage.rename(state.partialPath.c_str(), state.finalPath.c_str())) {
        state.error = "Failed to finish file on SD card";
        LOG_ERR("WEB", "[UPLOAD] Could not rename %s to %s", state.partialPath.c_str(), state.finalPath.c_str());
        Storage.remove(state.partialPath.c_str());
      }

      if (state.error.isEmpty()) {
        state.success = true;
        const unsigned long elapsed = millis() - uploadStartTime;
        const float avgKbps = (elapsed > 0) ? (state.size / 1024.0) / (elapsed / 1000.0) : 0;
        const float writePercent = (elapsed > 0) ? (totalWriteTime * 100.0 / elapsed) : 0;
        LOG_DBG("WEB", "[UPLOAD] Complete: %s (%d bytes in %lu ms, avg %.1f KB/s)", state.fileName.c_str(), state.size,
                elapsed, avgKbps);
        LOG_DBG("WEB", "[UPLOAD] Diagnostics: %d writes, total write time: %lu ms (%.1f%%)", writeCount, totalWriteTime,
                writePercent);

        onFileLanded(state.finalPath.c_str());
      }
    }
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    state.bufferPos = 0;  // Discard buffered data
    if (state.file) {
      state.file.close();
      // Deleted rather than kept: this path cannot be resumed, so the partial
      // would only ever be dead weight on the card.
      Storage.remove(state.partialPath.c_str());
    }
    state.error = "Upload aborted";
    LOG_DBG("WEB", "Upload aborted");
  }
}

void CrossPointWebServer::handleUploadPost(UploadState& state) const {
  if (state.success) {
    server->send(200, "text/plain", "File uploaded successfully: " + state.fileName);
  } else {
    const String error = state.error.isEmpty() ? "Unknown error during upload" : state.error;
    server->send(400, "text/plain", error);
  }
}

void CrossPointWebServer::handleCreateFolder() const {
  if (!server->hasArg("name")) {
    server->send(400, "text/plain", "Missing folder name");
    return;
  }

  const String folderName = server->arg("name");

  // Validate folder name
  if (folderName.isEmpty()) {
    server->send(400, "text/plain", "Folder name cannot be empty");
    return;
  }
  if (!FsHelpers::isSafePathComponent(folderName)) {
    LOG_DBG("WEB", "Rejected unsafe folder name: %s", folderName.c_str());
    server->send(400, "text/plain", "Invalid folder name");
    return;
  }
  if (WebDAVHandler::isProtectedPath(folderName)) {
    LOG_DBG("WEB", "Rejected protected folder name: %s", folderName.c_str());
    server->send(403, "text/plain", "Cannot create protected item");
    return;
  }

  String parentPath = "/";
  if (server->hasArg("path")) {
    parentPath = normalizeWebPath(server->arg("path"));
  }
  if (WebDAVHandler::isProtectedPath(parentPath)) {
    server->send(403, "text/plain", "Cannot create protected item");
    return;
  }

  String folderPath = parentPath;
  if (!folderPath.endsWith("/")) folderPath += "/";
  folderPath += folderName;

  LOG_DBG("WEB", "Creating folder: %s", folderPath.c_str());

  if (Storage.exists(folderPath.c_str())) {
    server->send(400, "text/plain", "Folder already exists");
    return;
  }

  if (Storage.mkdir(folderPath.c_str())) {
    LOG_DBG("WEB", "Folder created successfully: %s", folderPath.c_str());
    server->send(200, "text/plain", "Folder created: " + folderName);
  } else {
    LOG_DBG("WEB", "Failed to create folder: %s", folderPath.c_str());
    server->send(500, "text/plain", "Failed to create folder");
  }
}

void CrossPointWebServer::handleRename() const {
  if (!server->hasArg("path") || !server->hasArg("name")) {
    server->send(400, "text/plain", "Missing path or new name");
    return;
  }

  String itemPath = normalizeWebPath(server->arg("path"));
  String newName = server->arg("name");
  newName.trim();

  if (itemPath.isEmpty() || itemPath == "/") {
    server->send(400, "text/plain", "Invalid path");
    return;
  }
  if (newName.isEmpty()) {
    server->send(400, "text/plain", "New name cannot be empty");
    return;
  }
  if (newName.indexOf('/') >= 0 || newName.indexOf('\\') >= 0) {
    server->send(400, "text/plain", "Invalid file name");
    return;
  }
  if (WebDAVHandler::isProtectedPath(newName)) {
    server->send(403, "text/plain", "Cannot rename to protected name");
    return;
  }

  const String itemName = itemPath.substring(itemPath.lastIndexOf('/') + 1);
  if (WebDAVHandler::isProtectedPath(itemPath)) {
    server->send(403, "text/plain", "Cannot rename protected item");
    return;
  }
  if (conflictsWithActiveFetch(itemPath)) {
    server->send(409, "text/plain", "That file is being downloaded right now");
    return;
  }
  if (newName == itemName) {
    server->send(200, "text/plain", "Name unchanged");
    return;
  }

  if (!Storage.exists(itemPath.c_str())) {
    server->send(404, "text/plain", "Item not found");
    return;
  }

  HalFile file = Storage.open(itemPath.c_str());
  if (!file) {
    server->send(500, "text/plain", "Failed to open file");
    return;
  }
  if (file.isDirectory()) {
    file.close();
    server->send(400, "text/plain", "Only files can be renamed");
    return;
  }

  String parentPath = itemPath.substring(0, itemPath.lastIndexOf('/'));
  if (parentPath.isEmpty()) {
    parentPath = "/";
  }
  String newPath = parentPath;
  if (!newPath.endsWith("/")) {
    newPath += "/";
  }
  newPath += newName;

  if (Storage.exists(newPath.c_str())) {
    file.close();
    server->send(409, "text/plain", "Target already exists");
    return;
  }

  clearBookCache(itemPath.c_str());
  const bool success = file.rename(newPath.c_str());
  file.close();

  if (success) {
    LOG_DBG("WEB", "Renamed file: %s -> %s", itemPath.c_str(), newPath.c_str());
    crosspoint::sleep::windex::markDirtyIfSleepPath(itemPath.c_str());
    server->send(200, "text/plain", "Renamed successfully");
  } else {
    LOG_ERR("WEB", "Failed to rename file: %s -> %s", itemPath.c_str(), newPath.c_str());
    server->send(500, "text/plain", "Failed to rename file");
  }
}

void CrossPointWebServer::handleMove() const {
  if (!server->hasArg("path") || !server->hasArg("dest")) {
    server->send(400, "text/plain", "Missing path or destination");
    return;
  }

  String itemPath = normalizeWebPath(server->arg("path"));
  String destPath = normalizeWebPath(server->arg("dest"));

  if (itemPath.isEmpty() || itemPath == "/") {
    server->send(400, "text/plain", "Invalid path");
    return;
  }
  if (destPath.isEmpty()) {
    server->send(400, "text/plain", "Invalid destination");
    return;
  }

  const String itemName = itemPath.substring(itemPath.lastIndexOf('/') + 1);
  if (WebDAVHandler::isProtectedPath(itemPath)) {
    server->send(403, "text/plain", "Cannot move protected item");
    return;
  }
  if (conflictsWithActiveFetch(itemPath)) {
    server->send(409, "text/plain", "That file is being downloaded right now");
    return;
  }
  if (WebDAVHandler::isProtectedPath(destPath)) {
    server->send(403, "text/plain", "Cannot move into protected folder");
    return;
  }

  if (!Storage.exists(itemPath.c_str())) {
    server->send(404, "text/plain", "Item not found");
    return;
  }

  HalFile file = Storage.open(itemPath.c_str());
  if (!file) {
    server->send(500, "text/plain", "Failed to open file");
    return;
  }
  if (file.isDirectory()) {
    file.close();
    server->send(400, "text/plain", "Only files can be moved");
    return;
  }

  if (!Storage.exists(destPath.c_str())) {
    file.close();
    server->send(404, "text/plain", "Destination not found");
    return;
  }
  HalFile destDir = Storage.open(destPath.c_str());
  if (!destDir || !destDir.isDirectory()) {
    if (destDir) {
      destDir.close();
    }
    file.close();
    server->send(400, "text/plain", "Destination is not a folder");
    return;
  }
  destDir.close();

  String newPath = destPath;
  if (!newPath.endsWith("/")) {
    newPath += "/";
  }
  newPath += itemName;

  if (newPath == itemPath) {
    file.close();
    server->send(200, "text/plain", "Already in destination");
    return;
  }
  if (Storage.exists(newPath.c_str())) {
    file.close();
    server->send(409, "text/plain", "Target already exists");
    return;
  }

  clearBookCache(itemPath.c_str());
  const bool success = file.rename(newPath.c_str());
  file.close();

  if (success) {
    LOG_DBG("WEB", "Moved file: %s -> %s", itemPath.c_str(), newPath.c_str());
    // Either end of the move can be a sleep folder (in or out both change it).
    crosspoint::sleep::windex::markDirtyIfSleepPath(itemPath.c_str());
    crosspoint::sleep::windex::markDirtyIfSleepPath(newPath.c_str());
    server->send(200, "text/plain", "Moved successfully");
  } else {
    LOG_ERR("WEB", "Failed to move file: %s -> %s", itemPath.c_str(), newPath.c_str());
    server->send(500, "text/plain", "Failed to move file");
  }
}

void CrossPointWebServer::handleDelete() const {
  // To ensure backwards compatibility, plain `path` is mapped
  // to a single element JSON array.
  bool hasPathArg = server->hasArg("path");
  bool hasPathsArg = server->hasArg("paths");
  // Check 'paths' or `path` argument is provided
  if (!(hasPathArg || hasPathsArg)) {
    server->send(400, "text/plain", "Missing `path` or `paths` argument");
    return;
  }
  if (hasPathArg && hasPathsArg) {
    server->send(400, "text/plain", "Provide either 'path' or 'paths', not both");
    return;
  }

  String pathsArg;
  JsonDocument doc;
  DeserializationError error = DeserializationError(DeserializationError::Code::Ok);
  if (hasPathsArg) {
    pathsArg = server->arg("paths");
    error = deserializeJson(doc, pathsArg);
  } else {
    pathsArg = server->arg("path");
    doc.add(pathsArg);
  }
  if (error) {
    server->send(400, "text/plain", "Invalid paths format");
    return;
  }

  auto paths = doc.as<JsonArray>();
  if (paths.isNull() || paths.size() == 0) {
    server->send(400, "text/plain", "No paths provided");
    return;
  }

  // Iterate over paths and delete each item
  bool allSuccess = true;
  // Set when at least one deleted file was patched into the wallpaper index in
  // place; the index bookkeeping is then flushed once after the loop.
  bool wallpapersDeleted = false;
  String failedItems;

  for (const auto& p : paths) {
    auto itemPath = normalizeWebPath(p.as<String>());

    // Validate path
    if (itemPath.isEmpty() || itemPath == "/") {
      failedItems += itemPath + " (cannot delete root); ";
      allSuccess = false;
      continue;
    }

    if (WebDAVHandler::isProtectedPath(itemPath)) {
      failedItems += itemPath + " (protected file); ";
      allSuccess = false;
      continue;
    }

    // The fetch holds this file open and is still writing into its clusters;
    // freeing them underneath it corrupts the card, not just the download.
    if (conflictsWithActiveFetch(itemPath)) {
      failedItems += itemPath + " (being downloaded right now); ";
      allSuccess = false;
      continue;
    }

    if (!Storage.exists(itemPath.c_str())) {
      failedItems += itemPath + " (not found); ";
      allSuccess = false;
      continue;
    }

    // Decide whether it's a directory or file by opening it
    bool success = false;
    HalFile f = Storage.open(itemPath.c_str());
    if (f && f.isDirectory()) {
      // For folders, ensure empty before removing
      HalFile entry = f.openNextFile();
      if (entry) {
        entry.close();
        f.close();
        failedItems += itemPath + " (folder not empty); ";
        allSuccess = false;
        continue;
      }
      f.close();
      success = Storage.rmdir(itemPath.c_str());
    } else {
      // It's a file (or couldn't open as dir) — remove file
      if (f) f.close();
      // Measured while the file still exists: a delete is fully described by
      // its entry hash, so the index keeps the slot as a hole and the next
      // boot skips the folder walk entirely.
      const auto pendingDelete = crosspoint::sleep::windex::planDeletion(itemPath.c_str());
      success = Storage.remove(itemPath.c_str());
      clearBookCache(itemPath.c_str());
      if (success) {
        // Batched: a multi-select delete patches the snapshot per file but
        // pays the tail probe and the state.json write once, after the loop.
        crosspoint::sleep::windex::commitDeletion(pendingDelete, /*persist=*/false);
        if (pendingDelete.valid) {
          wallpapersDeleted = true;
        } else {
          crosspoint::sleep::windex::markDirtyIfSleepPath(itemPath.c_str());
        }
      }
    }

    if (!success) {
      failedItems += itemPath + " (deletion failed); ";
      allSuccess = false;
    }
  }

  if (wallpapersDeleted) crosspoint::sleep::windex::finishDeletions();

  if (allSuccess) {
    server->send(200, "text/plain", "All items deleted successfully");
  } else {
    server->send(500, "text/plain", "Failed to delete some items: " + failedItems);
  }
}

void CrossPointWebServer::handleSettingsPage() const {
  sendStaticContent(server.get(), SettingsPageHtml, sizeof(SettingsPageHtml), SettingsPageHtmlETag, "text/html");
  LOG_DBG("WEB", "Served settings page");
}

void CrossPointWebServer::handleGetPresets() const {
  JsonDocument doc;
  READER_PRESETS.toJson(doc);
  std::string out;
  serializeJson(doc, out);
  server->send(200, "application/json", out.c_str());
  LOG_DBG("WEB", "Served %zu reading presets", READER_PRESETS.getCount());
}

void CrossPointWebServer::handlePostPresets() {
  JsonDocument doc;
  if (!parseJsonBody(*server, doc)) return;
  if (!doc["presets"].is<JsonArrayConst>()) {
    server->send(400, "application/json", "{\"error\":\"Missing presets array\"}");
    return;
  }
  if (!READER_PRESETS.importFromJson(doc)) {
    server->send(500, "application/json", "{\"error\":\"Failed to save reading themes\"}");
    return;
  }
  char resp[48];
  snprintf(resp, sizeof(resp), "{\"count\":%zu}", READER_PRESETS.getCount());
  server->send(200, "application/json", resp);
  LOG_INF("WEB", "Imported %zu reading presets", READER_PRESETS.getCount());
}

void CrossPointWebServer::handleGetSettings() const {
  // Pass the SD font registry so the fontFamily setting's enumStringValues
  // includes SD-resident families — otherwise the web API only exposes the
  // three built-in fonts.
  const auto& settings = getSettingsList(&sdFontSystem.registry());

  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");
  server->sendContent("[");

  char output[512];
  constexpr size_t outputSize = sizeof(output);
  bool seenFirst = false;
  JsonDocument doc;

  for (const auto& s : settings) {
    if (!s.key) continue;  // Skip ACTION-only entries

    doc.clear();
    doc["key"] = s.key;
    doc["name"] = I18N.get(s.nameId);
    doc["category"] = I18N.get(s.category);

    switch (s.type) {
      case SettingType::TOGGLE: {
        doc["type"] = "toggle";
        if (s.valuePtr) {
          doc["value"] = static_cast<int>(SETTINGS.*(s.valuePtr));
        }
        break;
      }
      case SettingType::ENUM: {
        doc["type"] = "enum";
        if (s.valuePtr) {
          doc["value"] = static_cast<int>(SETTINGS.*(s.valuePtr));
        } else if (s.valueGetter) {
          doc["value"] = static_cast<int>(s.valueGetter());
        }
        // A table enum's 104 names do not fit this buffer or one JsonDocument on a small heap: they
        // are sent after the row, a few at a time.
        if (s.enumLabel) break;
        JsonArray options = doc["options"].to<JsonArray>();
        if (!s.enumStringValues.empty()) {
          for (const auto& opt : s.enumStringValues) {
            options.add(opt);
          }
        } else {
          for (const auto& opt : s.enumValues) {
            options.add(I18N.get(opt));
          }
        }
        // Retired values (see withHiddenEnumValues): the option list stays index-aligned
        // with the enum, because the browser sends the index back as the stored value, so
        // the retired ones are named here instead of removed and the page skips them.
        if (!s.hiddenEnumValues.empty()) {
          JsonArray hidden = doc["hiddenValues"].to<JsonArray>();
          for (const uint8_t value : s.hiddenEnumValues) {
            hidden.add(static_cast<int>(value));
          }
        }
        break;
      }
      case SettingType::VALUE: {
        doc["type"] = "value";
        if (s.valuePtr) {
          doc["value"] = s.shownValue(SETTINGS.*(s.valuePtr));
        }
        doc["min"] = s.shownValue(s.valueRange.min);
        doc["max"] = s.shownValue(s.valueRange.max);
        doc["step"] = s.valueRange.step;
        if (s.minutesPerStep) doc["minutesPerStep"] = s.minutesPerStep;
        break;
      }
      case SettingType::STRING: {
        doc["type"] = "string";
        if (s.stringGetter) {
          doc["value"] = s.stringGetter();
        } else if (s.stringMaxLen > 0) {
          doc["value"] = reinterpret_cast<const char*>(&SETTINGS) + s.stringOffset;
        }
        break;
      }
      default:
        continue;
    }

    const size_t written = serializeJson(doc, output, outputSize);
    if (written >= outputSize) {
      LOG_DBG("WEB", "Skipping oversized setting JSON for: %s", s.key);
      continue;
    }

    if (seenFirst) {
      server->sendContent(",");
    } else {
      seenFirst = true;
    }
    if (s.enumLabel) {
      // The row without its closing brace, then "options":[...] in chunks that reuse `output`.
      output[written - 1] = '\0';
      server->sendContent(output);
      server->sendContent(",\"options\":[");
      size_t used = 0;
      for (uint8_t i = 0; i < s.enumCount; i++) {
        char label[64];
        s.enumLabel(i, label, sizeof(label));
        // The labels are the zone table's: no quote, backslash or control character in them.
        used += snprintf(output + used, outputSize - used, "%s\"%s\"", i ? "," : "", label);
        if (used + 80 > outputSize || i + 1 == s.enumCount) {
          server->sendContent(output);
          used = 0;
          yield();
        }
      }
      server->sendContent("]}");
    } else {
      server->sendContent(output);
    }
    yield();                          // Yield to allow WiFi and other tasks to process during a slow send
    resetTaskWatchdogIfSubscribed();  // Reset watchdog: each sendContent() is a blocking network write
  }

  server->sendContent("]");
  server->sendContent("");
  LOG_DBG("WEB", "Served settings API");
}

void CrossPointWebServer::handlePostSettings() {
  JsonDocument doc;
  if (!parseJsonBody(*server, doc)) return;

  const auto& settings = getSettingsList(&sdFontSystem.registry());
  int applied = 0;

  for (const auto& s : settings) {
    if (!s.key) continue;
    if (!doc[s.key].is<JsonVariant>()) continue;

    switch (s.type) {
      case SettingType::TOGGLE: {
        const int val = doc[s.key].as<int>() ? 1 : 0;
        if (s.valuePtr) {
          SETTINGS.*(s.valuePtr) = val;
          applyFrontlightSetting(s.valuePtr);
        }
        applied++;
        break;
      }
      case SettingType::ENUM: {
        const int val = doc[s.key].as<int>();
        const int maxVal = s.enumLabel                  ? s.enumCount
                           : s.enumStringValues.empty() ? static_cast<int>(s.enumValues.size())
                                                        : static_cast<int>(s.enumStringValues.size());
        if (val >= 0 && val < maxVal && !s.isEnumValueHidden(static_cast<uint8_t>(val))) {
          if (s.valuePtr) {
            SETTINGS.*(s.valuePtr) = static_cast<uint8_t>(val);
          } else if (s.valueSetter) {
            s.valueSetter(static_cast<uint8_t>(val));
          }
          applied++;
        }
        break;
      }
      case SettingType::VALUE: {
        const int val = doc[s.key].as<int>() - s.displayOffset;
        if (val >= s.valueRange.min && val <= s.valueRange.max) {
          if (s.valuePtr) {
            SETTINGS.*(s.valuePtr) = static_cast<uint8_t>(val);
            applyFrontlightSetting(s.valuePtr);
          }
          applied++;
        }
        break;
      }
      case SettingType::STRING: {
        const std::string val = doc[s.key].as<std::string>();
        if (s.stringSetter) {
          s.stringSetter(val);
        } else if (s.stringMaxLen > 0) {
          char* ptr = reinterpret_cast<char*>(&SETTINGS) + s.stringOffset;
          strncpy(ptr, val.c_str(), s.stringMaxLen - 1);
          ptr[s.stringMaxLen - 1] = '\0';
        }
        applied++;
        break;
      }
      default:
        break;
    }
  }

  if (!SETTINGS.saveToFile()) {
    LOG_ERR("WEB", "Applied %d setting(s) but could not save them", applied);
    server->send(500, "text/plain", "Settings applied but not saved");
    return;
  }

  LOG_DBG("WEB", "Applied %d setting(s)", applied);
  server->send(200, "text/plain", String("Applied ") + String(applied) + " setting(s)");
}

// ---- OPDS Server API ----

void CrossPointWebServer::handleGetOpdsServers() const {
  const auto& servers = OPDS_STORE.getServers();

  // Stream JSON array incrementally to avoid allocating the full response in memory
  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");
  server->sendContent("[");

  JsonDocument doc;
  bool seenFirst = false;

  for (size_t i = 0; i < servers.size(); i++) {
    doc.clear();
    doc["index"] = i;
    doc["name"] = servers[i].name;
    doc["url"] = servers[i].url;
    doc["username"] = servers[i].username;
    // Never expose passwords over the API — only indicate whether one is set
    doc["hasPassword"] = !servers[i].password.empty();
    // Header names show; values are secrets and only report whether one is set.
    JsonArray headers = doc["headers"].to<JsonArray>();
    for (const auto& header : servers[i].customHeaders) {
      JsonObject entry = headers.add<JsonObject>();
      entry["name"] = header.name;
      entry["hasValue"] = !header.value.empty();
    }

    // Sized to this row: a fixed buffer silently dropped any server whose row outgrew it.
    const size_t outputSize = measureJson(doc) + 1;
    auto output = makeUniqueNoThrow<char[]>(outputSize);
    if (!output) {
      LOG_ERR("WEB", "OOM: %zu byte OPDS row", outputSize);
      continue;
    }
    serializeJson(doc, output.get(), outputSize);

    if (seenFirst) server->sendContent(",");
    seenFirst = true;
    server->sendContent(output.get());
    yield();                          // Yield to allow WiFi and other tasks to process during a slow send
    resetTaskWatchdogIfSubscribed();  // Reset watchdog: each sendContent() is a blocking network write
  }

  server->sendContent("]");
  server->sendContent("");
  LOG_DBG("WEB", "Served OPDS servers API (%zu servers)", servers.size());
}

void CrossPointWebServer::handlePostOpdsServer() {
  JsonDocument doc;
  if (!parseJsonBody(*server, doc)) return;

  // An edit starts from the stored server, so a field the page does not send (the password,
  // a header value, keepFilename) keeps its value.
  OpdsServer opdsServer;
  const bool isEdit = doc["index"].is<int>();
  if (isEdit) {
    const int idx = doc["index"].as<int>();
    const auto* existing = idx >= 0 ? OPDS_STORE.getServer(static_cast<size_t>(idx)) : nullptr;
    if (!existing) {
      server->send(400, "text/plain", "Invalid server index");
      return;
    }
    opdsServer = *existing;
  }
  opdsServer.name = doc["name"] | std::string("");
  opdsServer.url = doc["url"] | std::string("");
  opdsServer.username = doc["username"] | std::string("");

  // Each sent header replaces its slot: an empty name clears it, a missing value keeps the stored one.
  JsonArrayConst sentHeaders = doc["headers"].as<JsonArrayConst>();
  for (size_t slot = 0; slot < OpdsServer::MAX_CUSTOM_HEADERS && slot < sentHeaders.size(); slot++) {
    HttpHeader& header = opdsServer.customHeaders[slot];
    const std::string name = sentHeaders[slot]["name"] | std::string("");
    if (name.empty()) {
      header = HttpHeader{};
      continue;
    }
    header.name = name;
    if (sentHeaders[slot]["value"].is<const char*>() || sentHeaders[slot]["value"].is<std::string>()) {
      header.value = sentHeaders[slot]["value"] | std::string("");
    }
    if (!isValidHttpHeader(header.name, header.value)) {
      server->send(400, "text/plain", "Invalid custom header");
      return;
    }
  }

  // The password field is optional in the JSON payload. When absent (vs. present but empty),
  // we preserve the existing password — the web UI omits it when the user hasn't changed it.
  bool hasPasswordField = doc["password"].is<const char*>() || doc["password"].is<std::string>();
  std::string password = doc["password"] | std::string("");

  if (isEdit) {
    const int idx = doc["index"].as<int>();
    // Preserve existing password if not explicitly provided (opdsServer already holds it)
    if (hasPasswordField) opdsServer.password = password;
    OPDS_STORE.updateServer(static_cast<size_t>(idx), opdsServer);
    LOG_DBG("WEB", "Updated OPDS server at index %d", idx);
  } else {
    opdsServer.password = password;
    if (!OPDS_STORE.addServer(opdsServer)) {
      server->send(400, "text/plain", "Cannot add server (limit reached)");
      return;
    }
    LOG_DBG("WEB", "Added new OPDS server: %s", opdsServer.name.c_str());
  }

  server->send(200, "text/plain", "OK");
}

// Uses POST (not HTTP DELETE) because ESP32 WebServer doesn't support DELETE with body.
void CrossPointWebServer::handleDeleteOpdsServer() {
  JsonDocument doc;
  if (!parseJsonBody(*server, doc)) return;

  if (!doc["index"].is<int>()) {
    server->send(400, "text/plain", "Missing index");
    return;
  }

  int idx = doc["index"].as<int>();
  if (idx < 0 || idx >= static_cast<int>(OPDS_STORE.getCount())) {
    server->send(400, "text/plain", "Invalid server index");
    return;
  }

  // The sign-in token goes with the server it belongs to.
  if (const auto* removed = OPDS_STORE.getServer(static_cast<size_t>(idx))) {
    OPDS_TOKENS.put(OpdsTokenStore::keyFor(removed->url, removed->username), {});
  }
  OPDS_STORE.removeServer(static_cast<size_t>(idx));
  LOG_DBG("WEB", "Deleted OPDS server at index %d", idx);
  server->send(200, "text/plain", "OK");
}

// ---- Wi-Fi Credentials API ----

void CrossPointWebServer::handleGetWifiNetworks() const {
  const auto credentials = WIFI_STORE.getCredentialSummaries();

  // Stream JSON array incrementally to avoid allocating the full response in memory
  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "application/json", "");
  server->sendContent("[");

  char output[320];
  constexpr size_t outputSize = sizeof(output);
  JsonDocument doc;
  bool seenFirst = false;

  for (size_t i = 0; i < credentials.size(); i++) {
    doc.clear();
    doc["index"] = i;
    doc["ssid"] = credentials[i].ssid;
    // Never expose Wi-Fi passwords over the API — only indicate whether one is set
    doc["hasPassword"] = credentials[i].hasPassword;
    doc["isLastConnected"] = credentials[i].isLastConnected;

    const size_t written = serializeJson(doc, output, outputSize);
    if (written >= outputSize) continue;

    if (seenFirst) server->sendContent(",");
    seenFirst = true;
    server->sendContent(output);
    yield();                          // Yield to allow WiFi and other tasks to process during a slow send
    resetTaskWatchdogIfSubscribed();  // Reset watchdog: each sendContent() is a blocking network write
  }

  server->sendContent("]");
  server->sendContent("");
  LOG_DBG("WEB", "Served Wi-Fi credentials API (%zu network(s))", credentials.size());
}

void CrossPointWebServer::handlePostWifiNetwork() {
  JsonDocument doc;
  if (!parseJsonBody(*server, doc)) return;

  std::string ssid = doc["ssid"] | std::string("");
  if (ssid.empty()) {
    server->send(400, "text/plain", "SSID is required");
    return;
  }

  // The password field is optional in the JSON payload. When absent (vs. present but empty),
  // preserve the existing password for updates. Empty passwords are valid for open networks.
  bool hasPasswordField = doc["password"].is<const char*>() || doc["password"].is<std::string>();
  std::string password = doc["password"] | std::string("");

  if (doc["index"].is<int>()) {
    int idx = doc["index"].as<int>();
    if (idx < 0) {
      server->send(400, "text/plain", "Invalid network index");
      return;
    }
    const auto credential = WIFI_STORE.getCredentialAt(static_cast<size_t>(idx));
    if (!credential) {
      server->send(400, "text/plain", "Invalid network index");
      return;
    }

    const std::string oldSsid = credential->ssid;
    if (!hasPasswordField) {
      password = credential->password;
    }

    bool ok = true;
    if (oldSsid != ssid) {
      ok = WIFI_STORE.removeCredential(oldSsid) && WIFI_STORE.addCredential(ssid, password);
    } else {
      ok = WIFI_STORE.addCredential(ssid, password);
    }

    if (!ok) {
      server->send(400, "text/plain", "Failed to update Wi-Fi network");
      return;
    }

    LOG_DBG("WEB", "Updated Wi-Fi network at index %d (SSID: %s)", idx, ssid.c_str());
  } else {
    if (!WIFI_STORE.addCredential(ssid, password)) {
      server->send(400, "text/plain", "Cannot add network (limit reached)");
      return;
    }
    LOG_DBG("WEB", "Added Wi-Fi network: %s", ssid.c_str());
  }

  server->send(200, "text/plain", "OK");
}

// Uses POST (not HTTP DELETE) because ESP32 WebServer doesn't support DELETE with body.
void CrossPointWebServer::handleDeleteWifiNetwork() {
  JsonDocument doc;
  if (!parseJsonBody(*server, doc)) return;

  if (!doc["index"].is<int>()) {
    server->send(400, "text/plain", "Missing index");
    return;
  }

  int idx = doc["index"].as<int>();
  if (idx < 0) {
    server->send(400, "text/plain", "Invalid network index");
    return;
  }
  const auto ssid = WIFI_STORE.getSsidAt(static_cast<size_t>(idx));
  if (!ssid) {
    server->send(400, "text/plain", "Invalid network index");
    return;
  }

  if (!WIFI_STORE.removeCredential(*ssid)) {
    server->send(400, "text/plain", "Failed to delete Wi-Fi network");
    return;
  }

  LOG_DBG("WEB", "Deleted Wi-Fi network at index %d (SSID: %s)", idx, ssid->c_str());
  server->send(200, "text/plain", "OK");
}

// WebSocket callback trampoline
void CrossPointWebServer::wsEventCallback(uint8_t num, WStype_t type, uint8_t* payload, size_t length) {
  if (wsInstance) {
    wsInstance->onWebSocketEvent(num, type, payload, length);
  }
  // Stamped after the handler: checking a large partial before a RESUME offer can
  // block for minutes, and the client must not be called idle for the device's wait.
  if (num < WEBSOCKETS_SERVER_CLIENT_MAX) wsLastActivity[num] = type == WStype_DISCONNECTED ? 0 : millis();
}

// WebSocket event handler for fast binary uploads
// Protocol:
//   1. Client sends TEXT message: "START:<filename>:<size>:<path>"
//   2. Client sends BINARY messages with file data chunks
//   3. Server sends TEXT "PROGRESS:<received>:<total>" after each chunk
//   4. Server sends TEXT "DONE" or "ERROR:<message>" when complete
void CrossPointWebServer::onWebSocketEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t length) {
  noteActivity();
  switch (type) {
    case WStype_DISCONNECTED:
      LOG_DBG("WS", "Client %u disconnected", num);
      // Only clean up if this is the client that owns the active upload.
      // A new client may have already started a fresh upload before this
      // DISCONNECTED event fires (race condition on quick cancel + retry).
      // No wsUploadFile check: an upload waiting for the browser's answer to a
      // RESUME offer holds no open handle, and leaving it marked in progress
      // would refuse every upload after it.
      if (num == wsUploadClientNum && wsUploadInProgress) {
        abortWsUpload("WS", true, "client disconnected");
      }
      break;

    case WStype_CONNECTED: {
      LOG_DBG("WS", "Client %u connected", num);
      break;
    }

    case WStype_TEXT: {
      String msg = String((char*)payload);
      LOG_DBG("WS", "Text from client %u: %s", num, msg.c_str());

      if (msg.startsWith("START:")) {
        // Reject any START while an upload is already active to prevent
        // leaking the open wsUploadFile handle (owning client re-START included)
        if (wsUploadInProgress) {
          wsServer->sendTXT(num, "ERROR:Upload already in progress");
          break;
        }

        // Parse: START:<filename>:<size>:<path>
        int firstColon = msg.indexOf(':', 6);
        int secondColon = msg.indexOf(':', firstColon + 1);

        if (firstColon > 0 && secondColon > 0) {
          wsUploadFileName = msg.substring(6, firstColon);
          const String sizeToken = msg.substring(firstColon + 1, secondColon);
          if (!upload_path::parseExpectedSize(std::string_view{sizeToken.c_str(), sizeToken.length()}, wsUploadSize)) {
            LOG_DBG("WS", "START rejected: invalid size token '%s'", sizeToken.c_str());
            wsServer->sendTXT(num, "ERROR:Invalid START format");
            return;
          }
          const String rawPath = msg.substring(secondColon + 1);
          const auto target =
              upload_path::resolveUploadTarget(std::string_view{rawPath.c_str(), rawPath.length()},
                                               std::string_view{wsUploadFileName.c_str(), wsUploadFileName.length()});
          if (target.status != upload_path::Status::Ok) {
            LOG_DBG("WS", "START rejected: path '%s' file '%s' (%s)", rawPath.c_str(), wsUploadFileName.c_str(),
                    upload_path::errorMessage(target.status));
            wsServer->sendTXT(num, String("ERROR:") + upload_path::errorMessage(target.status));
            return;
          }
          wsUploadPath = target.dir.c_str();
          wsUploadReceived = 0;
          wsLastProgressSent = 0;
          wsUploadResumeOffered = 0;
          wsUploadAwaitingSeek = false;
          wsUploadStartTime = millis();

          wsUploadFinalPath = target.finalPath.c_str();
          wsUploadPartialPath = target.partialPath.c_str();

          resetTaskWatchdogIfSubscribed();
          if (Storage.exists(wsUploadFinalPath.c_str())) {
            LOG_DBG("WS", "Upload collision: %s", wsUploadFinalPath.c_str());
            wsServer->sendTXT(num, "ERROR:File already exists: " + wsUploadFileName);
            return;
          }

          if (!ensureUploadDirectory(target.dir)) {
            LOG_ERR("WS", "Failed to create folder: %s", target.dir.c_str());
            wsServer->sendTXT(num, "ERROR:Failed to create folder");
            return;
          }

          LOG_DBG("WS", "Starting upload: %s (%u bytes) to %s", wsUploadFileName.c_str(),
                  static_cast<unsigned>(wsUploadSize), wsUploadFinalPath.c_str());

          // One partial per folder. Nothing else ever deletes these, so without a
          // sweep the leftovers of uploads that were never retried would sit on
          // the card for good.
          partial_uploads::sweepFolder(wsUploadPath.c_str(), wsUploadPartialPath.c_str());
          resetTaskWatchdogIfSubscribed();

          // Is there a partial worth offering back? Only one shorter than the
          // file now being sent: anything else is a different file wearing the
          // same name, and appending to it would leave a tail of the old one
          // past the end of the new.
          size_t partialSize = 0;
          if (wsUploadSize > 0 && Storage.exists(wsUploadPartialPath.c_str())) {
            HalFile existing;
            if (Storage.openFileForRead("WS", wsUploadPartialPath, existing) && existing.isOpen()) {
              partialSize = static_cast<size_t>(existing.fileSize64());
              existing.close();
            }
            uint32_t partialCrc = 0;
            if (partialSize > 0 && partialSize < wsUploadSize &&
                crc32OfFilePrefix(wsUploadPartialPath, partialSize, partialCrc)) {
              // The browser decides: it hashes its own first `partialSize` bytes
              // and answers SEEK with either that offset or zero.
              wsUploadResumeOffered = partialSize;
              wsUploadAwaitingSeek = true;
              wsUploadClientNum = num;
              wsUploadInProgress = true;
              wsServer->sendTXT(num, "RESUME:" + String((uint32_t)partialSize) + ":" + String(partialCrc));
              break;
            }
            Storage.remove(wsUploadPartialPath.c_str());
          }

          resetTaskWatchdogIfSubscribed();
          if (!Storage.openFileForWrite("WS", wsUploadPartialPath, wsUploadFile)) {
            wsServer->sendTXT(num, "ERROR:Failed to create file");
            wsUploadInProgress = false;
            wsUploadClientNum = 255;
            return;
          }
          resetTaskWatchdogIfSubscribed();

          // Zero-byte upload: complete immediately without waiting for BIN frames
          if (wsUploadSize == 0) {
            // Explicit close() required: file-scope global persists beyond function scope
            wsUploadFile.close();
            if (!Storage.rename(wsUploadPartialPath.c_str(), wsUploadFinalPath.c_str())) {
              LOG_ERR("WS", "Could not rename %s to %s", wsUploadPartialPath.c_str(), wsUploadFinalPath.c_str());
              Storage.remove(wsUploadPartialPath.c_str());
              wsServer->sendTXT(num, "ERROR:Failed to create file");
              return;
            }
            wsLastCompleteName = wsUploadFileName;
            wsLastCompleteSize = 0;
            wsLastCompleteAt = millis();
            LOG_DBG("WS", "Zero-byte upload complete: %s", wsUploadFinalPath.c_str());
            onFileLanded(wsUploadFinalPath.c_str());
            wsServer->sendTXT(num, "DONE");
            wsLastProgressSent = 0;
            break;
          }

          wsUploadClientNum = num;
          wsUploadInProgress = true;
          wsServer->sendTXT(num, "READY");
        } else {
          wsServer->sendTXT(num, "ERROR:Invalid START format");
        }
      } else if (msg.startsWith("SEEK:")) {
        // The browser's answer to a RESUME offer: where to carry on from.
        if (!wsUploadAwaitingSeek || num != wsUploadClientNum) {
          wsServer->sendTXT(num, "ERROR:No upload in progress");
          break;
        }
        const String offsetToken = msg.substring(5);
        bool offsetValid = offsetToken.length() > 0;
        for (int i = 0; i < (int)offsetToken.length() && offsetValid; i++) {
          if (!isdigit((unsigned char)offsetToken[i])) offsetValid = false;
        }
        // Exactly one of two answers is allowed: the offset that was offered, or
        // nothing. Any other number is a client writing wherever it likes into a
        // file it did not send, so the upload ends rather than honouring it.
        const size_t requested = offsetValid ? (size_t)offsetToken.toInt() : 0;
        if (!offsetValid || (requested != 0 && requested != wsUploadResumeOffered)) {
          LOG_DBG("WS", "SEEK rejected: '%s'", offsetToken.c_str());
          abortWsUpload("WS", true, "bad resume offset");
          wsServer->sendTXT(num, "ERROR:Invalid resume offset");
          break;
        }

        wsUploadAwaitingSeek = false;
        wsUploadResumeOffered = 0;
        resetTaskWatchdogIfSubscribed();
        if (requested > 0) {
          // Read-write rather than truncating, so what is already there survives.
          wsUploadFile = Storage.open(wsUploadPartialPath.c_str(), O_RDWR);
          if (!wsUploadFile || !wsUploadFile.seek64(requested)) {
            // The browser is about to send from `requested`, so there is no
            // starting over from here: writing those bytes at the head of an
            // empty file would produce a book that is the right length and
            // wrong throughout. The upload ends instead, and the browser can
            // try again from a clean START.
            LOG_ERR("WS", "Could not resume %s at %u bytes", wsUploadPartialPath.c_str(), (unsigned)requested);
            abortWsUpload("WS", false, "resume failed");
            wsServer->sendTXT(num, "ERROR:Failed to resume file");
            return;
          }
          wsUploadReceived = requested;
          LOG_DBG("WS", "Resuming %s at %u bytes", wsUploadPartialPath.c_str(), (unsigned)requested);
        } else {
          wsUploadFile.close();
          if (!Storage.openFileForWrite("WS", wsUploadPartialPath, wsUploadFile)) {
            wsServer->sendTXT(num, "ERROR:Failed to create file");
            abortWsUpload("WS", false, "card open failed");
            return;
          }
          wsUploadReceived = 0;
        }
        wsLastProgressSent = wsUploadReceived;
        wsUploadStartTime = millis();
        wsServer->sendTXT(num, "READY");
      } else if (msg == "CANCEL") {
        // Explicit cancel from the browser: drop the partial file immediately rather than
        // keeping a half-written file on the card.
        if (wsUploadInProgress && num == wsUploadClientNum) {
          abortWsUpload("WS", false, "cancelled by client");
        }
        wsServer->sendTXT(num, "CANCELLED");
      }
      break;
    }

    case WStype_BIN: {
      if (!wsUploadInProgress || !wsUploadFile || num != wsUploadClientNum) {
        wsServer->sendTXT(num, "ERROR:No upload in progress");
        return;
      }

      size_t remaining = wsUploadSize - wsUploadReceived;
      if (length > remaining) {
        // Nothing of this frame was written, so what is on the card is still a
        // clean prefix and worth keeping.
        abortWsUpload("WS", true, "overflow");
        wsServer->sendTXT(num, "ERROR:Upload overflow");
        return;
      }
      resetTaskWatchdogIfSubscribed();
      size_t written = wsUploadFile.write(payload, length);
      resetTaskWatchdogIfSubscribed();

      if (written != length) {
        // A card with no room left is the usual cause, and keeping the partial
        // would leave it holding space that the retry needs.
        abortWsUpload("WS", false, "card write failed");
        wsServer->sendTXT(num, "ERROR:Write failed - disk full?");
        return;
      }

      wsUploadReceived += written;

      // Send progress update (every 64KB or at end)
      if (wsUploadReceived - wsLastProgressSent >= 65536 || wsUploadReceived >= wsUploadSize) {
        String progress = "PROGRESS:" + String(wsUploadReceived) + ":" + String(wsUploadSize);
        wsServer->sendTXT(num, progress);
        wsLastProgressSent = wsUploadReceived;
      }

      if (wsUploadReceived >= wsUploadSize) {
        // Explicit close() required: file-scope global persists beyond function scope
        wsUploadFile.close();
        wsUploadInProgress = false;
        wsUploadClientNum = 255;

        // The real name is taken only here, with every byte on the card. Until
        // this point the file browser and the library never saw it.
        if (!Storage.rename(wsUploadPartialPath.c_str(), wsUploadFinalPath.c_str())) {
          LOG_ERR("WS", "Could not rename %s to %s", wsUploadPartialPath.c_str(), wsUploadFinalPath.c_str());
          Storage.remove(wsUploadPartialPath.c_str());
          wsServer->sendTXT(num, "ERROR:Failed to finish file");
          wsLastProgressSent = 0;
          return;
        }

        wsLastCompleteName = wsUploadFileName;
        wsLastCompleteSize = wsUploadSize;
        wsLastCompleteAt = millis();

        unsigned long elapsed = millis() - wsUploadStartTime;
        float kbps = (elapsed > 0) ? (wsUploadSize / 1024.0) / (elapsed / 1000.0) : 0;

        LOG_DBG("WS", "Upload complete: %s (%d bytes in %lu ms, %.1f KB/s)", wsUploadFileName.c_str(), wsUploadSize,
                elapsed, kbps);

        onFileLanded(wsUploadFinalPath.c_str());

        wsServer->sendTXT(num, "DONE");
        wsLastProgressSent = 0;
      }
      break;
    }

    default:
      break;
  }
}

// --- Font management handlers ---

void CrossPointWebServer::handleFontsPage() const {
  sendStaticContent(server.get(), FontsPageHtml, sizeof(FontsPageHtml), FontsPageHtmlETag, "text/html");
  LOG_DBG("WEB", "Served fonts page");
}

void CrossPointWebServer::handleFontList() const {
  // Pick up any uploads/deletes that happened since the last reader load.
  const_cast<SdCardFontSystem&>(sdFontSystem).refreshIfDirty();
  const auto& families = sdFontSystem.registry().getFamilies();

  JsonDocument doc;
  JsonArray arr = doc["families"].to<JsonArray>();
  doc["maxFamilies"] = SdCardFontRegistry::MAX_SD_FAMILIES;
  // Only TTF-reader builds (the X4 Pro, PSRAM) render .ttf/.otf; the page
  // offers vector uploads only when this is true.
  doc["vectorFonts"] = kVectorFontUploads;

  for (const auto& family : families) {
    JsonObject fObj = arr.add<JsonObject>();
    fObj["name"] = family.name;

    // A vector family renders at any size: no size list, the page shows "scalable".
    JsonArray sizes = fObj["sizes"].to<JsonArray>();
    if (!family.hasTtf()) {
      for (uint8_t s : family.availableSizes()) {
        sizes.add(s);
      }
    }

    JsonArray files = fObj["files"].to<JsonArray>();
    auto addFile = [&files](const std::string& path) {
      JsonObject fileObj = files.add<JsonObject>();
      // Extract filename from full path
      const char* name = strrchr(path.c_str(), '/');
      fileObj["name"] = name ? name + 1 : path.c_str();

      // Stat the file for size
      HalFile f;
      if (Storage.openFileForRead("WEB", path.c_str(), f)) {
        fileObj["size"] = static_cast<unsigned long>(f.size());
        f.close();
      } else {
        fileObj["size"] = 0;
      }
    };
    for (const auto& file : family.files) addFile(file.path);
#ifdef CROSSPOINT_TTF_READER
    for (const auto& path : family.ttfFaces) {
      if (!path.empty()) addFile(path);
    }
#endif
  }

  String json;
  serializeJson(doc, json);
  server->send(200, "application/json", json);
}

void CrossPointWebServer::handleFontUploadData() {
  HTTPUpload& upload = server->upload();
  // A short write (card full, card pulled) invalidates the upload, so the partial
  // font is removed at the end instead of being reported as installed.
  auto flushFontUploadBuffer = [](FontUploadState& state) {
    if (state.bufferPos == 0) return true;
    const size_t written = state.file.write(state.buffer.data(), state.bufferPos);
    if (written != state.bufferPos) {
      LOG_ERR("WEB", "Font upload write failed: expected %zu, wrote %zu", state.bufferPos, written);
      state.valid = false;
    }
    state.bytesWritten += written;
    state.bufferPos = 0;
    return state.valid;
  };

  switch (upload.status) {
    case UPLOAD_FILE_START: {
      resetTaskWatchdogIfSubscribed();
      noteActivity();
      String family = server->arg("family");
      fontUpload.file = HalFile();
      fontUpload.filePath.clear();
      fontUpload.partialPath.clear();
      fontUpload.valid = false;
      fontUpload.magicChecked = false;
      fontUpload.isVector = false;
      fontUpload.bytesWritten = 0;
      fontUpload.bufferPos = 0;

      if (!FontInstaller::isValidFamilyName(family.c_str())) {
        LOG_ERR("WEB", "Invalid font family name: %s", family.c_str());
        break;
      }

      String filename = upload.filename;
      filename.replace(' ', '_');
      // Validate filename: rejects path traversal (../, /, \) and enforces
      // a .cpfont/.ttf/.otf basename of alphanumeric + hyphen + underscore.
      // Without this an attacker could supply
      // "../../.crosspoint/settings.json" as a "filename" and have it written
      // outside the fonts directory. Builds without the TTF reader (X4, X3)
      // only accept .cpfont.
      fontUpload.isVector = kVectorFontUploads && FontInstaller::isValidVectorFontFilename(filename.c_str());
      if (!fontUpload.isVector && !FontInstaller::isValidCpfontFilename(filename.c_str())) {
        LOG_ERR("WEB", "Invalid font filename: %s", filename.c_str());
        break;
      }

      // Create a temporary FontInstaller for directory creation
      FontInstaller installer(sdFontSystem.registry());
      if (!installer.ensureFamilyDir(family.c_str())) {
        LOG_ERR("WEB", "Failed to create font family dir");
        break;
      }

      char path[128];
      FontInstaller::buildFontPath(family.c_str(), filename.c_str(), path, sizeof(path));
      fontUpload.filePath = path;
      // Written to "<path>.part" like /upload: a bad upload must not truncate an
      // installed font of the same name.
      fontUpload.partialPath = FsHelpers::partialPathFor(path);

      if (!Storage.openFileForWrite("WEB", fontUpload.partialPath, fontUpload.file)) {
        LOG_ERR("WEB", "Failed to open font file for write: %s", fontUpload.partialPath.c_str());
        break;
      }

      fontUpload.valid = true;
      LOG_DBG("WEB", "Font upload started: %s -> %s", filename.c_str(), path);
      break;
    }

    case UPLOAD_FILE_WRITE: {
      // Invalid, END or ABORTED removes the partial.
      if (dropUploadIfCancelled()) fontUpload.valid = false;
      if (!fontUpload.valid) break;
      resetTaskWatchdogIfSubscribed();

      // Validate magic bytes on the first chunk. A first chunk shorter than the
      // magic is rejected too: skipping the check let any short body through.
      if (!fontUpload.magicChecked) {
        bool magicOk = upload.currentSize >= 8;
        if (magicOk && fontUpload.isVector) {
          // sfnt versions: 0x00010000 (TrueType), "OTTO" (CFF), "true" (Apple)
          static constexpr uint8_t kTtfMagic[4] = {0x00, 0x01, 0x00, 0x00};
          magicOk = memcmp(upload.buf, kTtfMagic, 4) == 0 || memcmp(upload.buf, "OTTO", 4) == 0 ||
                    memcmp(upload.buf, "true", 4) == 0;
        } else if (magicOk) {
          magicOk = memcmp(upload.buf, "CPFONT\0\0", 8) == 0;
        }
        if (!magicOk) {
          LOG_ERR("WEB", "Invalid font magic bytes");
          fontUpload.valid = false;
          break;
        }
        fontUpload.magicChecked = true;
      }
#ifdef CROSSPOINT_TTF_READER
      // TtfSdFont refuses a face above this cap at load; refuse the upload
      // instead of installing a font that never loads.
      if (fontUpload.isVector &&
          fontUpload.bytesWritten + fontUpload.bufferPos + upload.currentSize > ttfscan::TTF_MAX_FACE_BYTES) {
        LOG_ERR("WEB", "Vector font over %u bytes", static_cast<unsigned>(ttfscan::TTF_MAX_FACE_BYTES));
        fontUpload.valid = false;
        break;
      }
#endif

      // Buffer writes for efficiency
      size_t remaining = upload.currentSize;
      const uint8_t* src = upload.buf;
      while (remaining > 0) {
        size_t space = FontUploadState::BUFFER_SIZE - fontUpload.bufferPos;
        size_t chunk = (remaining < space) ? remaining : space;
        memcpy(fontUpload.buffer.data() + fontUpload.bufferPos, src, chunk);
        fontUpload.bufferPos += chunk;
        src += chunk;
        remaining -= chunk;

        if (fontUpload.bufferPos >= FontUploadState::BUFFER_SIZE) {
          if (!flushFontUploadBuffer(fontUpload)) break;
          resetTaskWatchdogIfSubscribed();
        }
      }
      break;
    }

    case UPLOAD_FILE_END: {
      // An empty body never reached the magic check.
      if (!fontUpload.magicChecked) fontUpload.valid = false;
      if (fontUpload.valid) flushFontUploadBuffer(fontUpload);
      if (fontUpload.file.isOpen()) {
        fontUpload.file.close();
      }

      if (fontUpload.valid) {
        // FAT rename never replaces, so the old font goes only once the new one is whole.
        if (Storage.exists(fontUpload.filePath.c_str())) Storage.remove(fontUpload.filePath.c_str());
        if (!Storage.rename(fontUpload.partialPath.c_str(), fontUpload.filePath.c_str())) {
          LOG_ERR("WEB", "Could not rename %s to %s", fontUpload.partialPath.c_str(), fontUpload.filePath.c_str());
          fontUpload.valid = false;
        }
      }
      if (!fontUpload.valid && !fontUpload.partialPath.empty()) {
        Storage.remove(fontUpload.partialPath.c_str());
      }

      LOG_DBG("WEB", "Font upload end: valid=%d, %zu bytes", fontUpload.valid, fontUpload.bytesWritten);
      break;
    }

    case UPLOAD_FILE_ABORTED: {
      if (fontUpload.file) {
        fontUpload.file.close();
      }
      if (!fontUpload.partialPath.empty()) {
        Storage.remove(fontUpload.partialPath.c_str());
      }
      fontUpload.valid = false;
      LOG_DBG("WEB", "Font upload aborted");
      break;
    }
  }
}

void CrossPointWebServer::handleFontUpload() {
  if (fontUpload.valid) {
    sdFontSystem.markRegistryDirty();
    server->send(200, "application/json", "{\"ok\":true}");
    LOG_DBG("WEB", "Font upload complete: %s", fontUpload.filePath.c_str());
  } else {
    server->send(400, "application/json", "{\"error\":\"Invalid font file\"}");
  }
}

void CrossPointWebServer::handleFontDelete() {
  String body = server->arg("plain");
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, body);

  if (err || !doc["family"].is<const char*>()) {
    server->send(400, "application/json", "{\"error\":\"Invalid request\"}");
    return;
  }

  const char* familyName = doc["family"];
  FontInstaller installer(sdFontSystem.registry());
  auto result = installer.deleteFamily(familyName);

  if (result == FontInstaller::Error::OK) {
    sdFontSystem.markRegistryDirty();
    server->send(200, "application/json", "{\"ok\":true}");
    LOG_DBG("WEB", "Deleted font family: %s", familyName);
  } else {
    server->send(500, "application/json", "{\"error\":\"Delete failed\"}");
    LOG_ERR("WEB", "Failed to delete font family: %s", familyName);
  }
}

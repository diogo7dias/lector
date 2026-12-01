#pragma once

#include <HalStorage.h>
#include <WebServer.h>
#include <WebSocketsServer.h>

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "WebPowerSavePolicy.h"

// Structure to hold file information
struct FileInfo {
  String name;
  size_t size;
  bool isEpub;
  bool isDirectory;
};

class CrossPointWebServer {
 public:
  struct WsUploadStatus {
    bool inProgress = false;
    size_t received = 0;
    size_t total = 0;
    std::string filename;
    std::string lastCompleteName;
    size_t lastCompleteSize = 0;
    unsigned long lastCompleteAt = 0;
  };

  // Used by POST upload handler
  struct UploadState {
    HalFile file;
    String fileName;
    String path = "/";
    size_t size = 0;
    size_t expectedSize = 0;
    bool hasExpectedSize = false;
    bool success = false;
    String error = "";
    /**
     * Where the file lands, and the ".part" name it is written under until it
     * gets there.
     *
     * A plain multipart POST has no way to say "carry on from byte N", so this
     * path is not resumable and does not pretend to be: a partial is deleted the
     * moment the upload fails. It still stages through ".part" so that a
     * connection dropped half way cannot leave a truncated book sitting in the
     * library waiting to be opened. The WebSocket path is the one that resumes.
     */
    String finalPath;
    String partialPath;

    // Upload write buffer - batches small writes into larger SD card operations
    // 4KB is a good balance: large enough to reduce syscall overhead, small enough
    // to keep individual write times short and avoid watchdog issues
    static constexpr size_t UPLOAD_BUFFER_SIZE = 4096;  // 4KB buffer
    std::vector<uint8_t> buffer;
    size_t bufferPos = 0;

    UploadState() { buffer.resize(UPLOAD_BUFFER_SIZE); }
  } upload;

  CrossPointWebServer();
  ~CrossPointWebServer();

  // Start the web server (call after WiFi is connected)
  void begin();

  void stop();

  // Call this periodically to handle client requests
  void handleClient();

  bool isRunning() const { return running; }

  WsUploadStatus getWsUploadStatus() const;

  // True while an upload or fetch runs, or a request came in the last few
  // seconds. The screens hosting the server hold auto-sleep off only then, so a
  // server left open with no client sleeps on the normal timeout.
  bool recentlyActive() const;
  // Public so WebDAV guards the same paths as the HTTP file API. True while a fetch is queued or running and `path` is
  // the file it writes, or a folder containing it.
  bool conflictsWithActiveFetch(const String& path) const;

  // Installs the cancel poll described on `cancelPoll`.
  void setCancelPoll(std::function<bool()> poll) { cancelPoll = std::move(poll); }
  // True once after the cancel poll dropped an HTTP upload, so the screen leaves too.
  bool takeUploadCancel() { return std::exchange(uploadCancelled, false); }

  // A single "fetch this URL onto the card" job. The POST handler only queues
  // one; the transfer itself runs from handleClient(), outside any request, so
  // the server keeps answering while it is in flight.
  struct FetchStatus {
    enum class State : uint8_t { Idle, Queued, Running, Done, Failed };
    State state = State::Idle;
    std::string url;
    std::string filename;
    std::string destPath;
    size_t received = 0;
    size_t total = 0;  // 0 when the server sends no Content-Length
    std::string error;
  };

  // Any request, upload or discovery packet: restarts the idle timer and brings the radio
  // out of modem sleep. The server's middleware only runs after a request body is fully
  // received, so the upload callbacks (HTTP, fonts, WebDAV PUT) call it at their start.
  void noteActivity() const;

 private:
  std::unique_ptr<WebServer> server = nullptr;
  std::unique_ptr<WebSocketsServer> wsServer = nullptr;
  bool running = false;
  bool apMode = false;  // true when running in AP mode, false for STA mode
  uint16_t port = 80;
  uint16_t wsPort = 81;      // WebSocket port
  int discoverySocket = -1;  // UDP discovery, -1 when closed
  void openDiscoverySocket();
  void closeDiscoverySocket();
  void answerDiscovery();

  // WebSocket upload state
  void onWebSocketEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t length);
  static void wsEventCallback(uint8_t num, WStype_t type, uint8_t* payload, size_t length);
  /**
   * Ends a WebSocket upload that did not finish.
   *
   * `keepPartial` decides the fate of the ".part" file: kept when the upload was
   * merely interrupted, so the next attempt resumes from it, and removed when
   * what is on the card cannot be trusted or the card had no room for it.
   */
  void abortWsUpload(const char* tag, bool keepPartial, const char* reason);

  // File scanning
  void scanFiles(const char* path, const std::function<void(FileInfo)>& callback) const;
  bool isEpubFile(const String& filename) const;

  // Request handlers
  void handleRoot() const;
  void handleJszip() const;
  void handleEpubOptimizer() const;
  void handleNotFound() const;
  void handleStatus() const;
  void handleReadingList() const;
  void handlePostFetch();
  void handleFetchStatus() const;
  void handleCancelFetch();
  void handleFileList() const;
  void handleFileListData() const;
  void handleDownload() const;
  void handleUpload(UploadState& state) const;
  void handleUploadPost(UploadState& state) const;
  void handleCreateFolder() const;
  void handleRename() const;
  void handleMove() const;
  void handleDelete() const;

  // URL fetch state. Only one job exists at a time: a second POST while one is
  // queued or running is refused rather than replacing it.
  FetchStatus fetch;
  bool fetchCancelRequested = false;
  bool fetchActive() const {
    return fetch.state == FetchStatus::State::Queued || fetch.state == FetchStatus::State::Running;
  }
  unsigned long lastFetchPumpAt = 0;
  // mutable: the upload callbacks are const and still count as traffic.
  mutable unsigned long lastRequestAt = 0;
  mutable web_power_save::State powerSave;
  // Polled between chunks of a running fetch and on each chunk of an HTTP upload
  // (upstream #3732). The activity sets it so the Back button still cancels while
  // the transfer holds the loop; without it the only way out is the reset pin.
  std::function<bool()> cancelPoll;
  mutable bool uploadCancelled = false;
  // Drops the client when the poll says cancel: WebServer then aborts the upload.
  bool dropUploadIfCancelled() const;
  void runQueuedFetch();
  void applyServerFilename(const std::string& contentDisposition);
  void pumpDuringFetch();

  // Settings handlers
  void handleSettingsPage() const;
  void handleGetSettings() const;
  void handlePostSettings();
  void handleGetPresets() const;
  void handlePostPresets();

  // Font management handlers
  void handleFontsPage() const;
  void handleFontList() const;
  void handleFontUpload();
  void handleFontUploadData();
  void handleFontDelete();

  // Font upload state
  struct FontUploadState {
    HalFile file;
    std::string filePath;
    std::string partialPath;
    bool valid = false;
    bool magicChecked = false;
    bool isVector = false;  // .ttf/.otf upload (CROSSPOINT_TTF_READER builds only) vs .cpfont
    size_t bytesWritten = 0;
    static constexpr size_t BUFFER_SIZE = 4096;
    std::vector<uint8_t> buffer;
    size_t bufferPos = 0;

    FontUploadState() { buffer.resize(BUFFER_SIZE); }
  } fontUpload;

  // OPDS server handlers
  void handleGetOpdsServers() const;
  void handlePostOpdsServer();
  void handleDeleteOpdsServer();

  // Wi-Fi credential handlers
  void handleGetWifiNetworks() const;
  void handlePostWifiNetwork();
  void handleDeleteWifiNetwork();
};

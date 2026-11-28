#include "NearbyFileTransferActivity.h"

#include <ArduinoJson.h>
#include <FsHelpers.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "CrossPointSettings.h"
#include "FontInstaller.h"
#include "I18nKeys.h"
#include "MappedInputManager.h"
#include "OpdsServerStore.h"
#include "ReaderPresetStore.h"
#include "SdCardFontSystem.h"
#include "WifiCredentialStore.h"
#include "activities/ActivityManager.h"
#include "activities/home/FileBrowserActivity.h"
#include "activities/reader/NearbyPositionReceiveActivity.h"
#include "util/BookCacheUtils.h"
#include "util/BookFilingNames.h"
#include "util/BusyTick.h"
#include "util/CredentialBundle.h"
#include "util/PartialUploads.h"
#include "util/PresetBundle.h"
#include "util/ProgressFile.h"

using namespace nearby_file;
using freeink::nearby::PacketType;

namespace {

constexpr const char* LOG_TAG = "NBFT";
constexpr uint8_t ESPNOW_CHANNEL = 1;
constexpr std::array<uint8_t, 6> BROADCAST_MAC = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

/** Where a received file lands. The card root, matching the web upload. */
constexpr const char* DESTINATION_FOLDER = bookfiling::ROOT_FOLDER;

}  // namespace

NearbyFileTransferActivity::NearbyFileTransferActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                       const Mode mode, std::string sourcePath,
                                                       std::string returnToReaderPath)
    : UiStatusActivity(activity_name::kNearbyFileTransfer, renderer, mappedInput),
      mode(mode),
      returnToReaderPath(std::move(returnToReaderPath)) {
  if (!sourcePath.empty()) sourcePaths.push_back(std::move(sourcePath));
}

std::unique_ptr<NearbyFileTransferActivity> NearbyFileTransferActivity::sendFontFamily(
    GfxRenderer& renderer, MappedInputManager& mappedInput, const std::string& familyName,
    std::vector<std::string> facePaths, const uint64_t totalBytes) {
  auto activity = std::make_unique<NearbyFileTransferActivity>(renderer, mappedInput, Mode::Send);
  activity->sourcePaths = std::move(facePaths);
  activity->sendFolder = std::string(nearby_file::FONT_FOLDER_ROOT) + "/" + familyName;
  activity->sendTotalBytes = totalBytes;
  return activity;
}

std::string NearbyFileTransferActivity::sendLabel() const {
  if (sendFolder.empty()) return sourceName;
  const std::string family = nearby_file::familyNameFromFolder(sendFolder);
  return family.empty() ? sourceName : family;
}

void NearbyFileTransferActivity::leave(const bool back) {
  if (!returnToReaderPath.empty()) {
    // Back returns to the reader menu that sent the book, when one did.
    back ? activityManager.goBackToReader(returnToReaderPath) : activityManager.goToReader(returnToReaderPath);
    return;
  }
  activityManager.popActivity();
}

void NearbyFileTransferActivity::onEnter() {
  UiStatusActivity::onEnter();

  if (mode == Mode::Choose) {
    requestUpdate(true);
    return;
  }

  // The web server and this cannot hold the radio at the same time.
  if (WiFi.getMode() != WIFI_OFF) {
    failed = true;
    errorMessage = tr(STR_NEARBY_RADIO_BUSY);
    requestUpdate(true);
    return;
  }

  if (mode == Mode::Send) {
    if (sourcePaths.empty() || !openCurrentSource()) {
      closeFiles();
      failed = true;
      errorMessage = tr(STR_NEARBY_CANNOT_READ_FILE);
      requestUpdate(true);
      return;
    }
  }

  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false);
  if (!transport.begin(ESPNOW_CHANNEL)) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    closeFiles();
    failed = true;
    errorMessage = tr(STR_NEARBY_RADIO_BUSY);
    requestUpdate(true);
    return;
  }
  transport.localMac(localMac.data());

  if (mode == Mode::Send) {
    session.beginSend(sourceName, sourceSize, millis());
    // The searching screen names what is on its way, so the line exists before
    // the first paint.
    refreshProgressLines();
  } else {
    session.beginReceive(millis());
  }
  requestUpdate(true);
}

bool NearbyFileTransferActivity::openCurrentSource() {
  if (sourceIndex >= sourcePaths.size()) return false;
  const std::string& path = sourcePaths[sourceIndex];
  sourceName = std::string(bookfiling::fileNameOf(path));
  if (outgoing.isOpen()) outgoing.close();
  if (!Storage.openFileForRead(LOG_TAG, path, outgoing) || !outgoing.isOpen()) return false;
  sourceSize = outgoing.fileSize64();
  if (sourceSize == 0 || sourceSize > MAX_TRANSFER_BYTES) {
    outgoing.close();
    return false;
  }
  sourcePosition = {};
  const std::string cacheDir = bookCacheDirForPath(path);
  if (!cacheDir.empty()) {
    HalFile progress;
    if (ProgressFile::openForRead("NFT", cacheDir, progress) && progress.fileSize() <= sourcePosition.bytes.size()) {
      sourcePosition.length = static_cast<uint8_t>(progress.fileSize());
      if (!sourcePosition.validFor(sourceName) ||
          progress.read(sourcePosition.bytes.data(), sourcePosition.length) != sourcePosition.length) {
        sourcePosition = {};
      }
    }
  }
  return true;
}

bool NearbyFileTransferActivity::restoreBookPosition() {
  const auto& position = pendingOffer.position;
  if (position.length == 0) return true;
  if (!position.validFor(destinationPath)) return false;
  const std::string cacheDir = bookCacheDirForPath(destinationPath);
  if (cacheDir.empty()) return false;
  if (!Storage.exists("/.crosspoint") && !Storage.mkdir("/.crosspoint")) return false;
  if (!Storage.exists(cacheDir.c_str()) && !Storage.mkdir(cacheDir.c_str())) return false;
  return ProgressFile::writeAtomic(cacheDir, position.bytes.data(), position.length);
}

void NearbyFileTransferActivity::advanceToNextSource() {
  sourceIndex++;
  if (!openCurrentSource()) {
    // The packet goes out directly rather than through the session: the file
    // just sent finished cleanly, so the session is done and has no cancel left
    // to raise. Without it the other reader would sit on a half-installed family
    // until its own timeout cleared it.
    if (hasChosenPeer) sendPacket(PacketType::Cancel, chosenPeerMac, 0, nullptr, 0);
    closeFiles();
    failed = true;
    errorMessage = tr(STR_NEARBY_CANNOT_READ_FILE);
    requestUpdate(true);
    return;
  }

  // A fresh session per file, sent straight to the reader already chosen: the
  // batch was agreed once, so repeating discovery would only ask again.
  session = TransferSession{};
  session.beginSend(sourceName, sourceSize, millis());
  session.choosePeer(chosenPeerMac, millis());
  lastDrawnPercent = -1;
  requestUpdate(true);
}

void NearbyFileTransferActivity::awaitNextGroupFile() {
  session = TransferSession{};
  session.beginReceive(millis());
  destinationPath.clear();
  partialPath.clear();
  lastDrawnPercent = -1;
  requestUpdate();
}

void NearbyFileTransferActivity::onExit() {
  if (mode == Mode::Choose) {
    Activity::onExit();
    return;
  }
  // Order matters: stop the radio before touching the card, so no chunk can
  // arrive for a file that is already closed.
  transport.end();
  WiFi.disconnect(false);
  WiFi.mode(WIFI_OFF);

  if (session.shouldDiscardPartialFile()) discardPartialFile();
  if (group.expectsMore()) discardPartialFamily();
  closeFiles();
  // A credential bundle holds passwords in the clear; sent, received or cut short, it
  // leaves the card with this screen.
  if (mode == Mode::Send) {
    for (const auto& path : sourcePaths) {
      if (credential_bundle::isBundleFilename(path) || preset_bundle::isBundleFilename(path)) {
        Storage.remove(path.c_str());
      }
    }
  }
  Storage.remove(credential_bundle::STAGING_PATH);
  Storage.remove(FsHelpers::partialPathFor(credential_bundle::STAGING_PATH).c_str());
  Storage.remove(preset_bundle::STAGING_PATH);
  Storage.remove(FsHelpers::partialPathFor(preset_bundle::STAGING_PATH).c_str());
  Activity::onExit();
}

bool NearbyFileTransferActivity::skipLoopDelay() { return session.state() == TransferState::TRANSFERRING; }

void NearbyFileTransferActivity::closeFiles() {
  if (outgoing.isOpen()) outgoing.close();
  if (incoming.isOpen()) incoming.close();
  destinationOpen = false;
}

void NearbyFileTransferActivity::importCredentialBundle() {
  const std::string path = destinationPath;
  destinationPath.clear();

  std::string json;
  {
    HalFile file;
    // The offer check caps a bundle's size; this is the read it protects.
    if (Storage.openFileForRead(LOG_TAG, path, file) && file.fileSize() <= MAX_CREDENTIAL_BUNDLE_BYTES) {
      json.reserve(static_cast<size_t>(file.fileSize()));
      char buffer[256];
      while (file.available()) {
        const int read = file.read(reinterpret_cast<uint8_t*>(buffer), sizeof(buffer));
        if (read <= 0) break;
        json.append(buffer, static_cast<size_t>(read));
      }
      file.close();
    }
  }
  // Gone either way, and before anything is applied: a bundle that turns out to be
  // malformed still had passwords in it.
  Storage.remove(path.c_str());

  credential_bundle::Bundle bundle;
  if (json.empty() || !credential_bundle::parse(json, bundle)) {
    LOG_ERR(LOG_TAG, "Credential bundle could not be read");
    credentialsMessage = tr(STR_CREDENTIALS_REJECTED);
    return;
  }

  int networks = 0;
  for (const auto& entry : bundle.wifi) {
    if (WIFI_STORE.addCredential(entry.ssid, entry.password)) networks++;
  }
  int servers = 0;
  for (const auto& entry : bundle.opds) {
    OpdsServer server;
    server.name = entry.name.empty() ? entry.url : entry.name;
    server.url = entry.url;
    server.username = entry.username;
    server.password = entry.password;
    if (OPDS_STORE.addServer(server)) servers++;
  }
  if (networks > 0) WIFI_STORE.saveToFile();
  if (servers > 0) OPDS_STORE.saveToFile();

  LOG_DBG(LOG_TAG, "Imported %d WiFi networks and %d OPDS servers", networks, servers);
  char buffer[96];
  std::snprintf(buffer, sizeof(buffer), tr(STR_CREDENTIALS_IMPORTED_FORMAT), networks, servers);
  credentialsMessage = buffer;
}

void NearbyFileTransferActivity::importPresetBundle() {
  const std::string path = destinationPath;
  destinationPath.clear();

  std::string json;
  {
    HalFile file;
    if (Storage.openFileForRead(LOG_TAG, path, file) && file.fileSize() <= MAX_PRESET_BUNDLE_BYTES) {
      json.reserve(static_cast<size_t>(file.fileSize()));
      char buffer[256];
      while (file.available()) {
        const int read = file.read(reinterpret_cast<uint8_t*>(buffer), sizeof(buffer));
        if (read <= 0) break;
        json.append(buffer, static_cast<size_t>(read));
      }
      file.close();
    }
  }
  Storage.remove(path.c_str());

  JsonDocument doc;
  if (json.empty() || deserializeJson(doc, json) != DeserializationError::Ok) {
    LOG_ERR(LOG_TAG, "Reading themes bundle could not be parsed");
    credentialsMessage = tr(STR_THEMES_REJECTED);
    return;
  }

  const int added = READER_PRESETS.mergeFromJson(doc);
  if (added < 0) {
    LOG_ERR(LOG_TAG, "Reading themes bundle rejected");
    credentialsMessage = tr(STR_THEMES_REJECTED);
    return;
  }

  LOG_DBG(LOG_TAG, "Imported %d reading themes", added);
  char buffer[96];
  std::snprintf(buffer, sizeof(buffer), tr(STR_THEMES_IMPORTED_FORMAT), added);
  credentialsMessage = buffer;
}

void NearbyFileTransferActivity::discardPartialFile() {
  if (partialPath.empty()) return;
  // Only reached when the bytes on the card are known to be wrong, or when the
  // card could not take them. A transfer that merely stopped early leaves its
  // ".part" in place for the next attempt to pick up.
  if (incoming.isOpen()) incoming.close();
  destinationOpen = false;
  Storage.remove(partialPath.c_str());
  LOG_DBG(LOG_TAG, "Removed the partly written file %s", partialPath.c_str());
  partialPath.clear();
  destinationPath.clear();
}

bool NearbyFileTransferActivity::openIncomingFile(const std::string& finalPath, const bool allowResume,
                                                  uint64_t& resumeOffset) {
  resumeOffset = 0;
  if (incoming.isOpen()) incoming.close();
  destinationOpen = false;
  partialPath = FsHelpers::partialPathFor(finalPath);

  // One partial per folder. Nothing else ever deletes these, so the leftovers of
  // transfers that were never retried would otherwise fill the card.
  partial_uploads::sweepFolder(FsHelpers::extractFolderPath(partialPath), allowResume ? partialPath : std::string());

  const uint64_t offeredSize = session.offeredSize();
  constexpr uint16_t CHUNK = TransferSession::chunkBytes();
  if (allowResume && Storage.exists(partialPath.c_str())) {
    uint64_t existingSize = 0;
    HalFile existing;
    if (Storage.openFileForRead(LOG_TAG, partialPath, existing) && existing.isOpen()) {
      existingSize = existing.fileSize64();
      existing.close();
    }
    // Three things have to hold before a byte of it is trusted. It must be no
    // longer than the file being offered, or it is a different file that happens
    // to share the name and appending would leave a tail of the old one past the
    // end of the new. It is trimmed to a whole number of chunks, because a chunk
    // is the unit both ends number and a half-written one has no sequence either
    // side could name. And it must stop short of the end, since a resume that
    // covers the whole file would have nothing left to send or to verify.
    const uint64_t aligned = existingSize - (existingSize % CHUNK);
    if (existingSize <= offeredSize && aligned > 0 && aligned < offeredSize) resumeOffset = aligned;
  }

  if (resumeOffset > 0) {
    // Opened read-write rather than for append: the checksum has to be rebuilt by
    // reading back what is already there before any new byte is written.
    incoming = Storage.open(partialPath.c_str(), O_RDWR);
    if (incoming.isOpen() && incoming.seek64(resumeOffset)) return true;
    if (incoming.isOpen()) incoming.close();
    resumeOffset = 0;
  }

  if (!Storage.openFileForWrite(LOG_TAG, partialPath, incoming) || !incoming.isOpen()) {
    LOG_ERR(LOG_TAG, "Could not open %s for writing", partialPath.c_str());
    partialPath.clear();
    return false;
  }
  return true;
}

bool NearbyFileTransferActivity::resumeIncomingFrom(const uint64_t resumeOffset) {
  auto buffer = makeUniqueNoThrow<uint8_t[]>(TransferSession::chunkBytes());
  if (!buffer) {
    LOG_ERR(LOG_TAG, "OOM: %u bytes", (unsigned)TransferSession::chunkBytes());
    return false;
  }

  // Reading back several megabytes takes seconds, so the loop lets the busy banner
  // say what is happening.
  const bool resumed =
      session.resumeFrom(resumeOffset, [this, &buffer](const uint64_t offset, const uint16_t length) -> const uint8_t* {
        if ((offset & 0xFFFF) == 0) busy::tick();
        if (!incoming.seek64(offset)) return nullptr;
        if (incoming.read(buffer.get(), length) != static_cast<int>(length)) return nullptr;
        return buffer.get();
      });
  // Back to where the next arriving chunk goes, whichever way the rebuild went:
  // the reader above left the handle wherever the last read finished.
  if (!incoming.seek64(resumed ? resumeOffset : 0)) return false;
  if (!resumed) {
    LOG_DBG(LOG_TAG, "Could not resume %s, taking it from the start", partialPath.c_str());
    return false;
  }
  LOG_DBG(LOG_TAG, "Resuming %s at %u bytes", partialPath.c_str(), (unsigned)resumeOffset);
  return true;
}

bool NearbyFileTransferActivity::resumeOutgoingFrom(const uint64_t resumeOffset) {
  auto buffer = makeUniqueNoThrow<uint8_t[]>(TransferSession::chunkBytes());
  if (!buffer) {
    LOG_ERR(LOG_TAG, "OOM: %u bytes", (unsigned)TransferSession::chunkBytes());
    return false;
  }

  const bool resumed =
      session.resumeFrom(resumeOffset, [this, &buffer](const uint64_t offset, const uint16_t length) -> const uint8_t* {
        if ((offset & 0xFFFF) == 0) busy::tick();
        if (!outgoing.seek64(offset)) return nullptr;
        if (outgoing.read(buffer.get(), length) != static_cast<int>(length)) return nullptr;
        return buffer.get();
      });
  if (resumed) LOG_DBG(LOG_TAG, "Sending %s from %u bytes", sourceName.c_str(), (unsigned)resumeOffset);
  return resumed;
}

bool NearbyFileTransferActivity::finishIncomingFile() {
  if (partialPath.empty()) return true;
  if (incoming.isOpen()) incoming.close();
  destinationOpen = false;

  if (!Storage.rename(partialPath.c_str(), destinationPath.c_str())) {
    // The bytes are all there and verified, so they are not thrown away; the file
    // simply keeps its ".part" name and stays out of the library until the card
    // is in a state where it can be renamed.
    LOG_ERR(LOG_TAG, "Could not rename %s to %s", partialPath.c_str(), destinationPath.c_str());
    errorMessage = tr(STR_NEARBY_CANNOT_WRITE_FILE);
    return false;
  }
  partialPath.clear();
  return true;
}

bool NearbyFileTransferActivity::sendPacket(const PacketType type, const std::array<uint8_t, 6>& peerMac,
                                            const uint32_t sequence, const void* payload,
                                            const uint16_t payloadLength) {
  std::array<uint8_t, freeink::nearby::MAX_PACKET_BYTES> packet = {};
  size_t length = 0;
  if (!freeink::nearby::encodePacket(packet.data(), packet.size(), type, session.sessionId(), sequence, payload,
                                     payloadLength, length)) {
    LOG_ERR(LOG_TAG, "Could not encode packet type %d", static_cast<int>(type));
    return false;
  }
  return transport.send(peerMac.data(), packet.data(), length);
}

void NearbyFileTransferActivity::sendChunk(const TransferAction& action) {
  if (!outgoing.isOpen()) {
    finishWithError(tr(STR_NEARBY_CANNOT_READ_FILE));
    return;
  }

  std::array<uint8_t, TransferSession::chunkBytes()> buffer = {};
  if (!outgoing.seek64(action.offset)) {
    finishWithError(tr(STR_NEARBY_CANNOT_READ_FILE));
    return;
  }
  const int read = outgoing.read(buffer.data(), action.length);
  if (read != static_cast<int>(action.length)) {
    finishWithError(tr(STR_NEARBY_CANNOT_READ_FILE));
    return;
  }

  // Marked sent even when the radio refused it: the session then retries the chunk on its
  // resend timer. Skipping this left the chunk "offered" forever and stalled the sender.
  if (!sendPacket(PacketType::Data, action.peerMac, action.sequence, buffer.data(), action.length)) {
    LOG_ERR(LOG_TAG, "Data send failed at offset %llu, will retry", static_cast<unsigned long long>(action.offset));
  }
  session.onChunkSent(buffer.data(), action.length, millis());
}

bool NearbyFileTransferActivity::writeChunk(const uint8_t* data, const size_t length) {
  if (!destinationOpen) return false;
  const size_t written = incoming.write(data, length);
  if (written != length) {
    // A card with no room left lands here rather than in a pre-flight check:
    // SdFat offers no cheap free-space figure, and scanning the volume would
    // stall the screen for seconds on a large card.
    LOG_ERR(LOG_TAG, "Short write: %u of %u bytes", (unsigned)written, (unsigned)length);
    return false;
  }
  return true;
}

void NearbyFileTransferActivity::finishWithError(const char* message) {
  errorMessage = message;
  session.cancel(millis());
  // The cancel packet is left for the next drain rather than sent from here:
  // this is reached from inside runSessionActions() while sending a chunk, and
  // draining again from within that loop would nest the same queue.
  discardPartialFile();
  closeFiles();
  requestUpdate(true);
}

void NearbyFileTransferActivity::handleOffer(const OfferPayload& offer, const std::array<uint8_t, 6>& sourceMac) {
  // A sender repeats its offer until the accept reaches it, so the same offer
  // arrives again while the file it announced is already being written. The
  // session ignores an offer once it is transferring, but this screen would
  // still act on it and reopen the destination, truncating what has landed so
  // far, so only a session still waiting for an offer takes one.
  const TransferState state = session.state();
  if (state != TransferState::LISTENING && state != TransferState::OFFER_PROMPT) return;

  const GroupDecision decision = group.decide(offer, sourceMac, millis());

  if (decision == GroupDecision::REJECT) {
    // Refused before the session hears about it. Between the faces of a family
    // this screen is listening again, and letting a stranger's offer through
    // only to reject it would end the shared session and take the half-received
    // family with it. The other device is told directly instead, so it stops
    // retrying while the family in progress carries on.
    sendPacket(PacketType::Reject, sourceMac, 0, nullptr, 0);
    return;
  }

  TransferEvent incomingEvent;
  incomingEvent.kind = TransferEventKind::OFFER;
  incomingEvent.sourceMac = sourceMac;
  incomingEvent.deviceName = offer.deviceName;
  incomingEvent.fileName = offer.fileName;
  incomingEvent.fileSize = offer.fileSize;
  session.onEvent(incomingEvent, millis());

  // The session drops an offer from anyone other than the sender it is already paired
  // with, so a third reader in range can offer without disturbing the transfer in
  // progress. Taking that offer here anyway would leave the prompt naming a stranger's
  // file while the accept applies ITS folder and type to the real sender's transfer,
  // which then fails the type check and refuses a book the reader did want.
  if (session.peerMacAddress() != sourceMac) return;

  pendingOffer = offer;
  if (decision == GroupDecision::AUTO_ACCEPT) acceptIncomingOffer();
}

std::string NearbyFileTransferActivity::prepareFontFolder(const std::string& familyName) {
  // An install never writes over a family that is already there. Merging two
  // versions of a font would leave a family made of faces from both, and
  // replacing one silently would throw away what the reader chose to keep, so
  // the answer is to say it is installed and let them delete it first.
  if (SdCardFontRegistry::findFamilyRoot(familyName.c_str()) != nullptr) {
    errorMessage = tr(STR_NEARBY_FONT_ALREADY_INSTALLED);
    return {};
  }

  const char* root = SdCardFontRegistry::defaultWriteRoot();
  if (!Storage.exists(root) && !Storage.mkdir(root)) {
    errorMessage = tr(STR_NEARBY_CANNOT_WRITE_FILE);
    return {};
  }

  const std::string folder = std::string(root) + "/" + familyName;
  if (!Storage.exists(folder.c_str()) && !Storage.mkdir(folder.c_str())) {
    errorMessage = tr(STR_NEARBY_CANNOT_WRITE_FILE);
    return {};
  }

  createdFamilyPath = folder;
  return folder;
}

void NearbyFileTransferActivity::discardPartialFamily() {
  if (createdFamilyPath.empty()) return;
  // Half a family is a font with sizes missing, which the reader would offer and
  // then fail to render at. It goes with the transfer that did not finish.
  if (incoming.isOpen()) incoming.close();
  destinationOpen = false;
  Storage.removeDir(createdFamilyPath.c_str());
  LOG_DBG(LOG_TAG, "Removed the half-installed font family %s", createdFamilyPath.c_str());
  createdFamilyPath.clear();
  destinationPath.clear();
  sdFontSystem.markRegistryDirty();
}

void NearbyFileTransferActivity::acceptIncomingOffer() {
  // The offered name is checked before anything is opened: it decides both
  // whether the file is allowed at all and what it may be called on the card.
  errorMessage.clear();
  const OfferCheck check = checkOffer(session.offeredName(), session.offeredSize(), UINT64_MAX, pendingOffer.folder);
  if (!check.accepted) {
    errorMessage =
        check.rejection == RejectReason::TOO_LARGE ? tr(STR_NEARBY_NO_ROOM) : tr(STR_NEARBY_UNSUPPORTED_FILE);
    session.rejectOffer(millis());
    runSessionActions();
    requestUpdate(true);
    return;
  }

  std::string resolved;
  const bool credBundle = check.safeFolder.empty() && credential_bundle::isBundleFilename(check.safeName);
  const bool themeBundle = check.safeFolder.empty() && preset_bundle::isBundleFilename(check.safeName);
  if (credBundle || themeBundle) {
    // Bundles land in /.crosspoint/ where the web file manager never serves them, under one
    // fixed name boot clears. FAT rename never overwrites, so a stale copy goes first.
    if (Storage.ensureDirectoryExists("/.crosspoint")) {
      resolved = credBundle ? credential_bundle::STAGING_PATH : preset_bundle::STAGING_PATH;
      Storage.remove(resolved.c_str());
    }
  } else if (check.safeFolder.empty()) {
    resolved = resolveDestination(
        DESTINATION_FOLDER, check.safeName, [](const std::string& path) { return Storage.exists(path.c_str()); },
        [](const std::string_view name, const std::string_view folder, const int index) {
          return bookfiling::destinationCandidate(name, folder, index);
        });
  } else {
    // A font face goes in beside the rest of its family under its own name: a
    // "Literata_14 (2).cpfont" would be a size the registry cannot read back.
    const std::string familyName = familyNameFromFolder(check.safeFolder);
    const std::string folder = createdFamilyPath.empty() ? prepareFontFolder(familyName) : createdFamilyPath;
    if (!folder.empty()) resolved = folder + "/" + check.safeName;
  }

  // A font face is never resumed. A family is wiped whole when its batch does not
  // finish, so there is no prefix left to pick up, and a face is small enough
  // that resending one costs less than reading it back to rebuild a checksum.
  const bool allowResume = check.safeFolder.empty() && !credBundle && !themeBundle;
  uint64_t resumeOffset = 0;
  bool opened = !resolved.empty() && openIncomingFile(resolved, allowResume, resumeOffset);
  // The offset settles before the accept goes out, because the accept is what
  // carries it to the sender. A prefix that cannot be read back is not resumed
  // from: the file starts again rather than build a checksum over bytes nobody
  // verified.
  if (opened && resumeOffset > 0 && !resumeIncomingFrom(resumeOffset)) {
    opened = openIncomingFile(resolved, false, resumeOffset);
  }

  if (!opened) {
    if (errorMessage.empty()) errorMessage = tr(STR_NEARBY_CANNOT_WRITE_FILE);
    session.rejectOffer(millis());
    runSessionActions();
    requestUpdate(true);
    return;
  }

  destinationPath = resolved;
  destinationOpen = true;
  group.onAccepted(pendingOffer, session.peerMacAddress(), millis());
  session.acceptOffer(resolved, millis());
  requestUpdate(true);
}

void NearbyFileTransferActivity::pumpRadio() {
  freeink::nearby::EspNowTransport::Event raw;
  while (transport.poll(raw)) {
    freeink::nearby::PacketView view;
    if (!freeink::nearby::decodePacket(raw.data.data(), raw.length, view)) continue;

    std::array<uint8_t, 6> sourceMac = raw.sourceMac;
    const uint32_t now = millis();

    // Data is the hot path and carries no app-level payload of its own: the
    // bytes go straight to the card once the session agrees they are due.
    if (view.type == PacketType::Data) {
      if (session.acceptChunk(view.sequence, view.payload, view.payloadLength, now)) {
        if (!writeChunk(view.payload, view.payloadLength)) finishWithError(tr(STR_NEARBY_CANNOT_WRITE_FILE));
      }
      continue;
    }

    TransferEvent incomingEvent;
    incomingEvent.sourceMac = sourceMac;

    switch (view.type) {
      case PacketType::Discover:
        incomingEvent.kind = TransferEventKind::DISCOVER;
        decodeNamePayload(view.payload, view.payloadLength, incomingEvent.deviceName);
        session.onEvent(incomingEvent, now);
        break;
      case PacketType::Advertise:
        incomingEvent.kind = TransferEventKind::ADVERTISE;
        decodeNamePayload(view.payload, view.payloadLength, incomingEvent.deviceName);
        session.onEvent(incomingEvent, now);
        break;
      case PacketType::Offer: {
        OfferPayload offer;
        if (decodeOfferPayload(view.payload, view.payloadLength, offer)) handleOffer(offer, sourceMac);
        break;
      }
      case PacketType::Accept: {
        incomingEvent.kind = TransferEventKind::ACCEPT;
        // An accept from firmware without resume carries no payload and decodes
        // to zero, which is the whole file from the start.
        decodeAcceptPayload(view.payload, view.payloadLength, incomingEvent.resumeBytes);
        session.onEvent(incomingEvent, now);
        const uint64_t resumeOffset = session.pendingResumeBytes();
        // The receiver will only acknowledge the chunk it asked for, so a sender
        // that cannot honour the offset would sit resending a chunk nobody wants
        // until the silence timeout. Saying so now ends it at once.
        if (resumeOffset > 0 && !resumeOutgoingFrom(resumeOffset)) finishWithError(tr(STR_NEARBY_CANNOT_READ_FILE));
        break;
      }
      case PacketType::Reject:
        incomingEvent.kind = TransferEventKind::REJECT;
        session.onEvent(incomingEvent, now);
        break;
      case PacketType::Ack:
        incomingEvent.kind = TransferEventKind::ACK;
        incomingEvent.sequence = view.sequence;
        session.onEvent(incomingEvent, now);
        break;
      case PacketType::Complete: {
        CompletePayload complete;
        if (!decodeCompletePayload(view.payload, view.payloadLength, complete)) break;
        incomingEvent.kind = TransferEventKind::COMPLETE;
        incomingEvent.crc32 = complete.crc32;
        session.onEvent(incomingEvent, now);
        // The file is only kept when the bytes on the card match what the sender
        // hashed, so flush before the verdict decides whether to delete it.
        if (destinationOpen) incoming.flush();
        break;
      }
      case PacketType::Result: {
        bool success = false;
        if (!decodeResultPayload(view.payload, view.payloadLength, success)) break;
        incomingEvent.kind = TransferEventKind::RESULT;
        incomingEvent.success = success;
        session.onEvent(incomingEvent, now);
        break;
      }
      case PacketType::Cancel:
        incomingEvent.kind = TransferEventKind::CANCEL;
        session.onEvent(incomingEvent, now);
        break;
    }
  }
}

void NearbyFileTransferActivity::runSessionActions() {
  const std::string deviceName = SETTINGS.getEffectiveDeviceName();
  std::array<uint8_t, freeink::nearby::MAX_PACKET_BYTES> payload = {};
  size_t payloadLength = 0;

  TransferAction action;
  while (session.nextAction(millis(), action)) {
    switch (action.kind) {
      case TransferActionKind::BROADCAST_DISCOVER:
        if (encodeNamePayload(deviceName, payload.data(), payload.size(), payloadLength)) {
          sendPacket(PacketType::Discover, BROADCAST_MAC, 0, payload.data(), payloadLength);
        }
        break;
      case TransferActionKind::SEND_ADVERTISE:
        if (encodeNamePayload(deviceName, payload.data(), payload.size(), payloadLength)) {
          sendPacket(PacketType::Advertise, action.peerMac, 0, payload.data(), payloadLength);
        }
        break;
      case TransferActionKind::SEND_OFFER: {
        OfferPayload offer;
        offer.deviceName = deviceName;
        offer.fileName = sourceName;
        offer.fileSize = sourceSize;
        offer.folder = sendFolder;
        offer.groupIndex = static_cast<uint8_t>(sourceIndex);
        offer.groupCount = static_cast<uint8_t>(sourcePaths.size());
        offer.groupTotalBytes = sendTotalBytes;
        offer.position = sourcePosition;
        if (encodeOfferPayload(offer, payload.data(), payload.size(), payloadLength)) {
          sendPacket(PacketType::Offer, action.peerMac, 0, payload.data(), payloadLength);
        }
        break;
      }
      case TransferActionKind::SEND_ACCEPT:
        // `offset` is how much of the file is already on the card: zero for a
        // fresh transfer, and where to pick up for one being resumed.
        if (encodeAcceptPayload(action.offset, payload.data(), payload.size(), payloadLength)) {
          sendPacket(PacketType::Accept, action.peerMac, 0, payload.data(), payloadLength);
        }
        break;
      case TransferActionKind::SEND_REJECT:
        sendPacket(PacketType::Reject, action.peerMac, 0, nullptr, 0);
        break;
      case TransferActionKind::SEND_DATA:
        sendChunk(action);
        break;
      case TransferActionKind::SEND_ACK:
        sendPacket(PacketType::Ack, action.peerMac, action.sequence, nullptr, 0);
        break;
      case TransferActionKind::SEND_COMPLETE: {
        CompletePayload complete;
        complete.crc32 = session.crc32();
        complete.totalBytes = sourceSize;
        if (encodeCompletePayload(complete, payload.data(), payload.size(), payloadLength)) {
          sendPacket(PacketType::Complete, action.peerMac, 0, payload.data(), payloadLength);
        }
        break;
      }
      case TransferActionKind::SEND_RESULT:
        if (encodeResultPayload(action.success, payload.data(), payload.size(), payloadLength)) {
          sendPacket(PacketType::Result, action.peerMac, 0, payload.data(), payloadLength);
        }
        break;
      case TransferActionKind::SEND_CANCEL:
        sendPacket(PacketType::Cancel, action.peerMac, 0, nullptr, 0);
        break;
    }
  }
}

bool NearbyFileTransferActivity::refreshPeerLabels() {
  std::vector<std::string> next;
  for (size_t index = 0; index < session.peerCount(); ++index) {
    const std::string& name = session.peerAt(index).name;
    // A reader answers the first broadcast before it has said what it is called,
    // so the row starts as the model name and is replaced when the name lands.
    next.push_back(name.empty() ? "Lector" : name);
  }
  if (next == peerLabels) return false;

  peerLabels = std::move(next);
  peerRows.clear();
  // Two passes: the strings must stop moving before their addresses are taken.
  peerRows.reserve(peerLabels.size());
  for (const std::string& label : peerLabels) peerRows.push_back(label.c_str());
  return true;
}

void NearbyFileTransferActivity::refreshOfferLines() {
  char buffer[220];
  const std::string family = nearby_file::familyNameFromFolder(pendingOffer.folder);
  if (!family.empty()) {
    // A family is one thing to the reader, so it is offered by name and by what
    // the whole set costs rather than face by face.
    std::snprintf(buffer, sizeof(buffer), tr(STR_NEARBY_FONT_OFFER_FORMAT), family.c_str(),
                  static_cast<unsigned>(pendingOffer.groupCount),
                  static_cast<unsigned>((pendingOffer.groupTotalBytes + 1023) / 1024));
  } else {
    std::snprintf(buffer, sizeof(buffer), tr(STR_NEARBY_SIZE_FORMAT), session.offeredName().c_str(),
                  static_cast<unsigned>((session.offeredSize() + 1023) / 1024));
  }
  offerLine = buffer;

  if (!session.peerName().empty()) {
    std::snprintf(buffer, sizeof(buffer), tr(STR_NEARBY_FROM_FORMAT), session.peerName().c_str());
    offerFromLine = buffer;
  } else {
    offerFromLine.clear();
  }
}

void NearbyFileTransferActivity::refreshProgressLines() {
  progressName = mode == Mode::Send ? sendLabel() : session.offeredName();

  const unsigned batchCount = mode == Mode::Send ? sourcePaths.size() : group.fileCount();
  const unsigned batchIndex = mode == Mode::Send ? sourceIndex + 1 : group.filesDone() + 1u;
  if (batchCount > 1) {
    char batch[48];
    std::snprintf(batch, sizeof(batch), tr(STR_NEARBY_FILE_OF_FORMAT), batchIndex, batchCount);
    progressBatchLine = batch;
  } else {
    progressBatchLine.clear();
  }
}

void NearbyFileTransferActivity::refreshDoneLine() {
  // A file whose bytes verified but whose rename did not take is not a success
  // story, so what went wrong is what the finished screen says.
  if (!errorMessage.empty()) {
    doneLine = errorMessage;
    return;
  }
  const std::string installedFamily =
      mode == Mode::Receive ? nearby_file::familyNameFromFolder(pendingOffer.folder) : std::string();
  char buffer[220];
  if (!installedFamily.empty()) {
    std::snprintf(buffer, sizeof(buffer), tr(STR_NEARBY_FONT_INSTALLED_FORMAT), installedFamily.c_str());
    doneLine = buffer;
  } else if (!credentialsMessage.empty()) {
    doneLine = credentialsMessage;
  } else if (mode == Mode::Receive && !destinationPath.empty()) {
    std::snprintf(buffer, sizeof(buffer), tr(STR_NEARBY_SAVED_AS_FORMAT),
                  std::string(bookfiling::fileNameOf(destinationPath)).c_str());
    doneLine = buffer;
  } else {
    doneLine.clear();
  }
}

UiStatusActivity::StatusView NearbyFileTransferActivity::statusView() const {
  StatusView view;
  view.title = tr(STR_NEARBY_TRANSFER);
  if (mode == Mode::Choose) {
    view.title = tr(STR_NEARBY_SYNC);
    view.sections[0].paragraph = tr(STR_NEARBY_SEND_HINT);
    chooseLabels = {tr(STR_NEARBY_RECEIVE_POSITION), tr(STR_NEARBY_RECEIVE_FILE), tr(STR_NEARBY_SEND)};
    view.choiceList = chooseLabels.data();
    view.choiceListCount = chooseLabels.size();
    view.confirmHint = tr(STR_SELECT);
    return view;
  }
  if (failed) {
    view.lines = {errorMessage.c_str(), nullptr, nullptr, nullptr};
    return view;
  }

  switch (session.state()) {
    case TransferState::DISCOVERING:
    case TransferState::LISTENING:
      view.lines = {mode == Mode::Send ? tr(STR_NEARBY_LOOKING_FOR_READERS) : tr(STR_NEARBY_WAITING_TO_RECEIVE),
                    mode == Mode::Send ? progressName.c_str() : nullptr, nullptr, nullptr};
      break;
    case TransferState::PEERS_FOUND:
      // The readers that answered, as the answers themselves: one row each,
      // chosen with the same key or tap as any other list.
      view.lines = {tr(STR_NEARBY_CHOOSE_READER), nullptr, nullptr, nullptr};
      view.choiceList = peerRows.data();
      view.choiceListCount = static_cast<int>(peerRows.size());
      view.confirmHint = tr(STR_SELECT);
      break;
    case TransferState::OFFER_SENT:
      view.lines = {tr(STR_NEARBY_SENDING_FILE), sourceName.c_str(), nullptr, nullptr};
      break;
    case TransferState::OFFER_PROMPT:
      view.lines = {tr(STR_NEARBY_OFFER_QUESTION), offerLine.c_str(),
                    offerFromLine.empty() ? nullptr : offerFromLine.c_str(), nullptr};
      view.choices = {tr(STR_NEARBY_ACCEPT), tr(STR_NEARBY_DECLINE)};
      view.confirmHint = tr(STR_SELECT);
      break;
    case TransferState::TRANSFERRING:
    case TransferState::VERIFYING:
      view.lines = {session.state() == TransferState::VERIFYING || outgoing.isOpen() ? tr(STR_NEARBY_SENDING_FILE)
                                                                                     : tr(STR_NEARBY_RECEIVING_FILE),
                    progressName.c_str(), progressBatchLine.empty() ? nullptr : progressBatchLine.c_str(), nullptr};
      view.showProgress = true;
      view.progressValue = session.progressPercent();
      view.progressMax = 100;
      view.backHint = tr(STR_CANCEL);
      break;
    case TransferState::DONE:
      view.lines = {errorMessage.empty() ? tr(STR_NEARBY_TRANSFER_DONE) : errorMessage.c_str(),
                    doneLine.empty() ? nullptr : doneLine.c_str(), nullptr, nullptr};
      break;
    case TransferState::REJECTED:
      view.lines = {errorMessage.empty() ? tr(STR_NEARBY_OFFER_DECLINED) : errorMessage.c_str(), nullptr, nullptr,
                    nullptr};
      break;
    case TransferState::CANCELLED:
      view.lines = {tr(STR_NEARBY_TRANSFER_CANCELLED), nullptr, nullptr, nullptr};
      break;
    case TransferState::FAILED:
      view.lines = {tr(STR_NEARBY_TRANSFER_FAILED), errorMessage.empty() ? nullptr : errorMessage.c_str(), nullptr,
                    nullptr};
      break;
  }
  return view;
}

void NearbyFileTransferActivity::onChoiceActivated(const int index) {
  if (mode == Mode::Choose) {
    if (index == 0) {
      auto receive = makeUniqueNoThrow<NearbyPositionReceiveActivity>(renderer, mappedInput);
      if (!receive) {
        LOG_ERR(LOG_TAG, "OOM: position receiver");
        return;
      }
      activityManager.replaceFromOpener(std::move(receive), ActivityManager::Opener::NearbyChoose);
    } else if (index == 1) {
      activityManager.replaceFromOpener(
          makeUniqueNoThrow<NearbyFileTransferActivity>(renderer, mappedInput, Mode::Receive),
          ActivityManager::Opener::NearbyChoose);
    } else if (index == 2) {
      activityManager.replaceFromOpener(makeUniqueNoThrow<FileBrowserActivity>(renderer, mappedInput, std::string()),
                                        ActivityManager::Opener::NearbyChoose);
    }
    return;
  }
  const TransferState state = session.state();
  if (state == TransferState::PEERS_FOUND) {
    if (index < 0 || index >= static_cast<int>(session.peerCount())) return;
    chosenPeerMac = session.peerAt(index).mac;
    hasChosenPeer = true;
    session.choosePeer(chosenPeerMac, millis());
    requestUpdate(true);
    return;
  }
  if (state != TransferState::OFFER_PROMPT) return;
  if (index == 0) {
    acceptIncomingOffer();
    return;
  }
  session.rejectOffer(millis());
  runSessionActions();
  requestUpdate(true);
}

// Back during a live transfer tells the other reader rather than just
// vanishing, so it stops waiting instead of timing out.
void NearbyFileTransferActivity::onBackButton() {
  if (mode != Mode::Choose && !failed) {
    session.cancel(millis());
    runSessionActions();
  }
  leave(/*back=*/true);
}

// Confirm dismisses startup failures and a completed file whose progress could not be saved.
void NearbyFileTransferActivity::onConfirmButton() {
  if (failed || (session.state() == TransferState::DONE && !errorMessage.empty())) leave();
}

bool NearbyFileTransferActivity::handleCustomInput() {
  if (mode == Mode::Choose || failed) return false;

  pumpRadio();
  runSessionActions();

  const TransferState state = session.state();

  if (state == TransferState::TRANSFERRING) {
    const int percent = session.progressPercent();
    if (percent != lastDrawnPercent && millis() - lastProgressDrawMs >= PROGRESS_REDRAW_INTERVAL_MS) {
      lastProgressDrawMs = millis();
      lastDrawnPercent = percent;
      refreshProgressLines();
      requestUpdate();
    }
    return false;
  }

  // A finished transfer closes its files immediately rather than at exit, so the
  // last bytes are on the card before the screen says so.
  if (state == TransferState::DONE && destinationOpen) {
    incoming.flush();
    // The file takes its real name only here, with every byte written and the
    // sender's checksum matched. Until this point the library cannot see it.
    if (finishIncomingFile()) {
      if (!restoreBookPosition()) {
        errorMessage = tr(STR_NEARBY_CANNOT_WRITE_FILE);
      } else if (!bookCacheDirForPath(destinationPath).empty()) {
        returnToReaderPath = destinationPath;
      }
    }
    // A credential bundle is not a file the reader keeps: it is read, applied, and
    // removed. Doing it the moment the bytes land means the passwords sit on the
    // card for as short a time as possible.
    if (mode == Mode::Receive && credential_bundle::isBundleFilename(destinationPath)) importCredentialBundle();
    if (mode == Mode::Receive && preset_bundle::isBundleFilename(destinationPath)) importPresetBundle();
  }
  if (session.shouldDiscardPartialFile() && !partialPath.empty()) discardPartialFile();

  if (state == TransferState::DONE && mode == Mode::Receive && group.expectsMore()) {
    group.onFileDone(millis());
    if (group.expectsMore()) {
      awaitNextGroupFile();
      return false;
    }
    if (!createdFamilyPath.empty()) {
      // The family is whole: let the font list pick it up without a reboot.
      createdFamilyPath.clear();
      sdFontSystem.markRegistryDirty();
    }
  }

  if (state == TransferState::DONE && mode == Mode::Send && sourceIndex + 1 < sourcePaths.size()) {
    advanceToNextSource();
    return false;
  }

  if (state == TransferState::REJECTED || state == TransferState::CANCELLED || state == TransferState::FAILED) {
    discardPartialFamily();
  }

  // A sender that walked out of range mid-family leaves nothing half-installed
  // and nothing waiting to be taken without a prompt.
  if (mode == Mode::Receive && group.isStale(millis())) {
    discardPartialFamily();
    group.reset();
  }

  if ((state == TransferState::DONE || state == TransferState::REJECTED || state == TransferState::CANCELLED ||
       state == TransferState::FAILED) &&
      autoReturnAt == 0 && (state != TransferState::DONE || errorMessage.empty())) {
    autoReturnAt = millis() + AUTO_RETURN_DELAY_MS;
  }
  if (autoReturnAt != 0 && millis() >= autoReturnAt) {
    leave();
    return true;
  }

  // A reader that names itself after answering changes only its own row, which
  // none of the counters below would notice.
  const bool peersRenamed = state == TransferState::PEERS_FOUND && refreshPeerLabels();
  if (peersRenamed) requestUpdate();

  if (state != renderedState || session.peerCount() != renderedPeerCount || choiceIndex() != renderedSelection) {
    // Whatever changed, its text is rebuilt before the paint that shows it.
    if (state == TransferState::PEERS_FOUND) refreshPeerLabels();
    if (state == TransferState::OFFER_PROMPT) refreshOfferLines();
    if (state == TransferState::TRANSFERRING || state == TransferState::VERIFYING) refreshProgressLines();
    if (state == TransferState::DONE) refreshDoneLine();
    renderedState = state;
    renderedPeerCount = session.peerCount();
    renderedSelection = choiceIndex();
    requestUpdate();
  }
  return false;
}

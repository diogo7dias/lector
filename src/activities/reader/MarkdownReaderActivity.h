#pragma once

#include <Epub/MarkdownSection.h>
#include <Txt.h>

#include <memory>
#include <string>

#include "CrossPointSettings.h"
#include "ReaderPrefs.h"
#include "ReaderProgressSaveDebouncer.h"
#include "ReaderUtils.h"
#include "ReadingTime.h"
#include "SimpleReaderShortcut.h"
#include "TxtBookActivity.h"
#include "components/OptionPopup.h"

class MarkdownReaderActivity final : public TxtBookActivity {
  std::unique_ptr<Txt> txt_;
  std::unique_ptr<MarkdownSection> section_;

  int currentPage_ = 0;
  int totalPages_ = 0;
  int pagesUntilFullRefresh_ = 0;
  int sessionPages_ = 0;
  reading_time::Tracker readingTime_;
  int64_t todayBaseSeconds_ = -1;
  bool initialized_ = false;
  bool quietBuild_ = false;

  int marginTop_ = 0;
  int marginRight_ = 0;
  int marginBottom_ = 0;
  int marginLeft_ = 0;

  ReaderUtils::ButtonPressLatch backLatch_;
  OptionPopup menuPopup_;
  ReaderProgressSaveDebouncer progressSaveDebouncer_;

  Txt* book() const override { return txt_.get(); }
  void onPrefsChanged() override;

  void initializeReader();
  void relayoutPreservingPercent();
  void renderPage();
  void renderStatusBar() const;
  std::string currentHeadingTitle() const;
  void pageTurn(bool forward);
  void jumpToAdjacentHeading(bool forward);
  void openMenuPopup();
  void openTocPopup();
  void saveProgress(uint32_t page);
  void loadProgress();

 public:
  explicit MarkdownReaderActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::unique_ptr<Txt> txt,
                                  int initialRefreshCountdown)
      : TxtBookActivity(activity_name::kMarkdownReader, "MDR", renderer, mappedInput),
        txt_(std::move(txt)),
        pagesUntilFullRefresh_(initialRefreshCountdown) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool isReaderActivity() const override { return true; }
  bool isBookContext() const override { return true; }
  bool runBoundAction(uint8_t function) override;
  bool appliesNightMode() const override { return true; }
  void onRevealed() override { pagesUntilFullRefresh_ = 0; }
  bool handleForcedRefresh() override {
    {
      RenderLock lock(*this);
      pagesUntilFullRefresh_ = 0;
    }
    requestUpdate();
    return true;
  }
  ScreenshotInfo getScreenshotInfo() const override;
};

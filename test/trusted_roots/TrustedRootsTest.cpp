#include <gtest/gtest.h>

#include "ReleaseUrls.h"
#include "TrustedRoots.h"

using trusted_roots::forUrl;

TEST(TrustedRoots, TheFirmwareUpdateHostsAreVerified) {
  EXPECT_EQ(forUrl(release_urls::LATEST), trusted_roots::GITHUB);
  EXPECT_EQ(forUrl(release_urls::LIST), trusted_roots::GITHUB);
  EXPECT_EQ(forUrl("https://github.com/any-owner/lector/releases/download/x/firmware.bin"), trusted_roots::GITHUB);
  EXPECT_EQ(forUrl("https://release-assets.githubusercontent.com/a?b=c"), trusted_roots::GITHUB);
  EXPECT_EQ(forUrl("HTTPS://API.GITHUB.COM:443/x"), trusted_roots::GITHUB);
}

// The update check must outlive a rename of the GitHub account: the repository goes by its
// id, never by owner/name.
TEST(ReleaseUrls, NameTheRepositoryByItsId) {
  EXPECT_STREQ(release_urls::LATEST, "https://api.github.com/repositories/1289221091/releases/latest");
  EXPECT_STREQ(release_urls::LIST, "https://api.github.com/repositories/1289221091/releases?per_page=1");
}

TEST(TrustedRoots, TheDefaultSyncServerIsVerified) {
  EXPECT_EQ(forUrl("https://sync.crosspointreader.com/users/auth"), trusted_roots::CROSSPOINT_SYNC);
}

TEST(TrustedRoots, LookalikeAndOtherHostsGetNoDedicatedRoots) {
  EXPECT_EQ(forUrl("https://evilgithub.com/x"), nullptr);
  EXPECT_EQ(forUrl("https://github.com.evil.net/x"), nullptr);
  EXPECT_EQ(forUrl("https://my-calibre.local:8080/opds"), nullptr);
  EXPECT_EQ(forUrl("http://api.github.com/x"), nullptr);  // plain http has no TLS to verify
}

namespace {
struct FakeClient {
  const char* roots = nullptr;
  bool pinSet = false;
  const uint8_t* pin = nullptr;
  void setCACert(const char* r) { roots = r; }
  void setPinnedCert(const uint8_t* p) {
    pinSet = true;
    pin = p;
  }
};
}  // namespace

TEST(TrustedRoots, AUserServerIsVerifiedAgainstThePublicRootsWithItsPin) {
  const uint8_t pin[32] = {1};
  FakeClient http;
  trusted_roots::apply(http, "https://my-calibre.local:8080/opds", pin);
  EXPECT_EQ(http.roots, trusted_roots::PUBLIC);
  EXPECT_EQ(http.pin, pin);
}

TEST(TrustedRoots, ThePinnedHostsIgnoreAUserPin) {
  const uint8_t pin[32] = {1};
  FakeClient http;
  trusted_roots::apply(http, "https://api.github.com/x", pin);
  EXPECT_EQ(http.roots, trusted_roots::GITHUB);
  EXPECT_FALSE(http.pinSet);
}

TEST(TrustedRoots, PlainHttpGetsNoTlsSettings) {
  FakeClient http;
  trusted_roots::apply(http, "http://my-calibre.local/opds");
  EXPECT_EQ(http.roots, nullptr);
  EXPECT_FALSE(http.pinSet);
}

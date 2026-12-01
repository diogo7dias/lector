#include <gtest/gtest.h>

#include <string>

#include "network/UploadPath.h"

using upload_path::parseExpectedSize;
using upload_path::resolveUploadTarget;
using upload_path::Status;
using upload_path::validateUploadDir;

TEST(UploadPath, AcceptsRootAndNestedFolders) {
  auto root = resolveUploadTarget("/", "book.epub");
  EXPECT_EQ(root.status, Status::Ok);
  EXPECT_EQ(root.dir, "/");
  EXPECT_EQ(root.finalPath, "/book.epub");
  EXPECT_EQ(root.partialPath, "/book.epub.part");

  auto emptyDir = resolveUploadTarget("", "book.epub");
  EXPECT_EQ(emptyDir.status, Status::Ok);
  EXPECT_EQ(emptyDir.dir, "/");

  auto nested = resolveUploadTarget("/Books/Series/Vol 1/", "ch1.epub");
  EXPECT_EQ(nested.status, Status::Ok);
  EXPECT_EQ(nested.dir, "/Books/Series/Vol 1");
  EXPECT_EQ(nested.finalPath, "/Books/Series/Vol 1/ch1.epub");
  EXPECT_EQ(nested.partialPath, "/Books/Series/Vol 1/ch1.epub.part");
}

TEST(UploadPath, RejectsUnsafeComponentsWithoutCollapsing) {
  EXPECT_EQ(resolveUploadTarget("/Books/../secret", "a.epub").status, Status::UnsafeComponent);
  EXPECT_EQ(resolveUploadTarget("/Books/./sub", "a.epub").status, Status::UnsafeComponent);
  EXPECT_EQ(resolveUploadTarget("/Books//sub", "a.epub").status, Status::UnsafeComponent);
  EXPECT_EQ(resolveUploadTarget("//Books", "a.epub").status, Status::UnsafeComponent);
  EXPECT_EQ(resolveUploadTarget("/Books\\sub", "a.epub").status, Status::UnsafeComponent);
  EXPECT_EQ(resolveUploadTarget("/Books", "..").status, Status::UnsafeComponent);
  EXPECT_EQ(resolveUploadTarget("/Books", "sub/a.epub").status, Status::UnsafeComponent);
  EXPECT_EQ(resolveUploadTarget("/Books", "sub\\a.epub").status, Status::UnsafeComponent);
  EXPECT_EQ(resolveUploadTarget("/Books", "").status, Status::EmptyName);
}

TEST(UploadPath, RejectsProtectedPathsAndPartialExtension) {
  EXPECT_EQ(resolveUploadTarget("/.crosspoint", "wifi.json").status, Status::ProtectedPath);
  EXPECT_EQ(resolveUploadTarget("/Books/.hidden", "a.epub").status, Status::ProtectedPath);
  EXPECT_EQ(resolveUploadTarget("/Books/System Volume Information", "a.epub").status, Status::ProtectedPath);
  EXPECT_EQ(resolveUploadTarget("/Books/XTCache", "a.epub").status, Status::ProtectedPath);
  EXPECT_EQ(resolveUploadTarget("/Books", ".DS_Store").status, Status::ProtectedPath);
  EXPECT_EQ(resolveUploadTarget("/", "CROSSP~1").status, Status::ProtectedPath);
  EXPECT_EQ(resolveUploadTarget("/Books", "half.epub.part").status, Status::PartialExtension);
  EXPECT_EQ(resolveUploadTarget("/Books", "half.epub.PART").status, Status::PartialExtension);
}

TEST(UploadPath, EnforcesDepthAndLengthLimits) {
  std::string okDeep;
  for (size_t i = 0; i < upload_path::MAX_UPLOAD_DEPTH; ++i) okDeep += "/d";
  std::string outDir;
  EXPECT_EQ(validateUploadDir(okDeep, outDir), Status::Ok);

  const std::string tooDeep = okDeep + "/extra";
  EXPECT_EQ(validateUploadDir(tooDeep, outDir), Status::TooDeep);

  const std::string longName(upload_path::MAX_UPLOAD_PATH_LEN, 'a');
  EXPECT_EQ(resolveUploadTarget("/Books", longName).status, Status::TooLong);
}

TEST(UploadPath, ParsesExpectedSizeWithinFat32Limit) {
  size_t parsed = 0;
  EXPECT_TRUE(parseExpectedSize("0", parsed));
  EXPECT_EQ(parsed, 0u);

  EXPECT_TRUE(parseExpectedSize("123456", parsed));
  EXPECT_EQ(parsed, 123456u);

  EXPECT_TRUE(parseExpectedSize("4294967295", parsed));
  EXPECT_EQ(parsed, 0xFFFFFFFFu);

  EXPECT_FALSE(parseExpectedSize("", parsed));
  EXPECT_FALSE(parseExpectedSize("+", parsed));
  EXPECT_FALSE(parseExpectedSize("-1", parsed));
  EXPECT_FALSE(parseExpectedSize("12abc", parsed));
  EXPECT_FALSE(parseExpectedSize("4294967296", parsed));
  EXPECT_FALSE(parseExpectedSize("999999999999999999999", parsed));
}

find_package(Python3 COMPONENTS Interpreter)
find_program(NODE_EXECUTABLE node)

if(Python3_FOUND AND NODE_EXECUTABLE)
  add_test(NAME FolderUploadHelpers
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_folder_upload.py
            ${NODE_EXECUTABLE}
            ${REPO_ROOT}/src/network/html/FilesPage.html)
else()
  message(WARNING "FolderUploadHelpers test skipped: needs python3 and node")
endif()

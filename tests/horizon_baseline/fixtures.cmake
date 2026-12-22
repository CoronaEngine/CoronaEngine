# Attach only on explicit request. This file can live outside the engine worktree
# so both versions use exactly the same captures without editing the baseline.
include("${CMAKE_CURRENT_LIST_DIR}/../vision_baseline/attach.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/../optics_baseline/attach.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/../ui_baseline/attach.cmake")

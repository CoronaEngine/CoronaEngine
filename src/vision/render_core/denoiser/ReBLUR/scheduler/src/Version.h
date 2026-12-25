#define STR_HELPER(x) #x
#define STR(x) STR_HELPER(x)

/*
Versioning rules:
- give version to someone - increment version before and after for tracking
- BUILD - preserves binary compatibility
- MINOR - settings & descs change
- MAJOR - major feature update, API change
- keep the public scheduler header and reference fixture version in sync
*/

#define VERSION_MAJOR                   4
#define VERSION_MINOR                   14
#define VERSION_BUILD                   3

#define VERSION_STRING STR(VERSION_MAJOR.VERSION_MINOR.VERSION_BUILD encoding=REBLUR_NORMAL_ENCODING.REBLUR_ROUGHNESS_ENCODING)

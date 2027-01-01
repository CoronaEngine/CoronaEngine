#include <host/services/application.h>
#include <host/services/presentation.h>

/* Both sides of the host/plugin boundary must be usable from C. */
_Static_assert(sizeof(corona_application_api) > 0, "application service");
_Static_assert(sizeof(corona_editor_api) > 0, "editor service");
_Static_assert(sizeof(corona_presentation_api) > 0, "presentation service");

// The smallest neui client: never run (the subproject test only configures).
#include <neui/neui.h>

int main(int, char**)
{
  neui_init();
  return neui_get_api(nullptr) ? 0 : 1;
}

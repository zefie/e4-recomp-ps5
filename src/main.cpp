// e4 - ReXGlue Recompiled Project

#include <rex/app/title_app.h>

#include "generated/default/e4_init.h"

class E4App : public rex::app::TitleApp {
 public:
  E4App() : TitleApp("e4", GetRecompiledModule()) {}
};

REX_TITLE_APP(E4App)

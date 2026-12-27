// e4 - ReXGlue Recompiled Project

#include <rex/app/title_app.h>

#include "e4_online.h"
#include "generated/default/e4_init.h"

class E4App : public rex::app::TitleApp {
 public:
  E4App() : TitleApp("e4", GetRecompiledModule()) {}

 protected:
  rex::Result<void> OnTitleLaunch(rex::kernel::TitleRuntime& title) override {
    E4AchievementsStart(title);
    E4PresetStart(title);
    return TitleApp::OnTitleLaunch(title);
  }
  void OnTitleUnload(rex::kernel::TitleRuntime& title) override {
    E4AchievementsStop();
    TitleApp::OnTitleUnload(title);
  }
};

REX_TITLE_APP(E4App)

#include "PatternLauncher.hpp"

// HUITre: the pattern controller with 8 slots (src/PatternLauncher.hpp; sAiSOn has 16)
Model *modelHUITRE = createModel<PatternLauncher<8>, PatternLauncherWidget<8>>("HUITre");

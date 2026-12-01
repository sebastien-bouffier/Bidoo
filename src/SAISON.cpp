#include "PatternLauncher.hpp"

// sAiSOn: the pattern controller with 16 slots (src/PatternLauncher.hpp; HUITre has 8)
Model *modelSAISON = createModel<PatternLauncher<16>, PatternLauncherWidget<16>>("SAISON");

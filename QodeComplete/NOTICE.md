# NOTICE

QodeComplete
Copyright (C) 2026 QodeComplete contributors

This product is a modified version of QodeAssist
(https://github.com/Palm1r/QodeAssist), Copyright (C) 2024-2026 Petr Mironychev,
licensed under GPL-3.0-or-later with the additional attribution terms of GPLv3 §7(b)
that are reproduced in the LICENSE file.

Derived files and the modifications applied:

| File in QodeComplete | Origin in QodeAssist | Modifications |
|---|---|---|
| src/llmsuggestion.h / .cpp | completion/LLMSuggestion.hpp / .cpp | namespace and include path only |
| src/buttonaspect.h | settings/ButtonAspect.hpp | moved into the QodeComplete namespace, visibility helpers removed |
| src/completioncontroller.* | completion/CodeCompletionController.* | reduced to a single completion engine, added debounce timer and language detection |
| src/completionengine.* | completion/FimCompletionEngine.*, providers/OpenAI*Provider.*, templates/OpenAI*.hpp | rewritten on top of QNetworkAccessManager, direct support for Chat Completions and Responses APIs |
| src/qodecompletesettings.* | settings/CodeCompletionSettings.*, GeneralSettings* | reduced to the options required for API access |

The original copyright notices were preserved in every derived source file.
"QodeAssist" is a project of Petr Mironychev and is not affiliated with QodeComplete.

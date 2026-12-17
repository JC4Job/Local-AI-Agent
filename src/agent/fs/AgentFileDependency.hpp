#pragma once

/*
 * AgentFileDependency - the folders and files the agent depends on, each named once. ChatAgentConfig
 * (AgentConfig.hpp) starts its settings from them, and restore_config.exe writes the files named here.
 *
 * Folders, relative to the program's folder. A settings file names them relative to the config folder, hence the
 * ..\ in front there.
 *
 *   scripts:   the search scripts.
 *   knowledge: the documents reader.py writes.
 *   rag index: the passage index the knowledge base search keeps of them.
 *   workspace: where write_file puts a file named without a full path, and the folder execute_code runs in,
 *              so the files a script makes with a relative path land there too, not next to the program.
 *   life:      each agent's life (bio/EndocrineSystem.hpp), one file per agent; see ChatAgentConfig::LifeFile.
 *   avatar:    each agent's avatar (anim/Avatar.hpp), one folder per agent; see ChatAgentConfig::AvatarFolder.
 *   speech:    whisper's model, with which Speak makes out what is said on this computer, and its voice detector,
 *              which keeps noise from being written as words (speech/SpeechWhisper.hpp).
 *
 * Files, relative to the config folder: settings.txt and the prompt files. config\defaults\ has the prompts'
 * factory copies.
 *
 * NOTE: writing a file anywhere outside the workspace asks the user first.
 *
 * NOTE: every field is static constexpr, so no instance is needed: AgentFileDependency::ScriptsDir works
 * anywhere, in static functions too.
 */
struct AgentFileDependency {
    // Folders, relative to the program's folder.
    static constexpr const char* ScriptsDir   = "scripts";
    static constexpr const char* KnowledgeDir = "data\\knowledge";
    static constexpr const char* RagIndex     = "data\\rag\\knowledge.idx";
    static constexpr const char* WorkspaceDir = "workspace";
    static constexpr const char* LifeDir      = "data\\life";
    static constexpr const char* AvatarDir    = "data\\avatar";
    static constexpr const char* SpeechModel    = "data\\whisper\\ggml-small-q5_1.bin";
    static constexpr const char* SpeechVadModel = "data\\whisper\\ggml-silero-v6.2.0.bin";

    // Files, relative to the config folder.
    static constexpr const char* Settings             = "settings.txt";
    static constexpr const char* SystemPromptFile     = "system_prompt.txt";
    static constexpr const char* AutonomousPromptFile = "autonomous_prompt.txt";
    static constexpr const char* ControlPromptFile    = "control_prompt.txt";  // Agent control (AgentControl.hpp)
};

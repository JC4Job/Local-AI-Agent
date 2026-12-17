#pragma once

/*
 * AgentToolDescriptions - what the model reads about each tool, each text written once. ChatAgentConfig
 * (AgentConfig.hpp) starts its tool_* settings from them, and settings.txt can replace any of them (one line each),
 * so a description can be tuned without a rebuild.
 *
 * NOTE: every field is static constexpr, so no instance is needed: AgentToolDescriptions::AgWriteFile works
 * anywhere, in static functions too.
 */
struct AgentToolDescriptions {
    /*
     * The default of use_model_crutch: whether the word lists (fs/AgentFileAction.hpp, AgentSearchAction.hpp)
     * steer which tools the model gets (ChatAgent::StartTask and ContinueTask):
     *
     *   - a file task hides search_knowledge_base and search_internet,
     *   - a request to delete stops write_file from emptying a file,
     *   - a request for the internet has it searched before the knowledge base.
     *
     * true for a small model (llama3.2), which cannot choose its tools alone. settings.txt, this computer's file
     * or an agent's file can set use_model_crutch = false for a model that can: it then gets every tool for every
     * message and the lists are not used.
     */
    static constexpr bool AgUseModelCrutch = true;

    static constexpr const char* AgWriteFile =
        "Creates or replaces a text file with the content given, creating its folders, and returns its full path. "
        "Use it to create or save a script, a program, a text or any other file. It does not run anything. A path "
        "without a folder puts the file in the workspace folder. Writing outside the workspace folder, or a script "
        "with code that could do harm, happens only if the user allows it.";
    static constexpr const char* AgDeleteFile =
        "Deletes one file, or an empty folder. Use it when the user asks to delete, remove or erase a file. "
        "write_file cannot delete a file. A path without a folder is a file in the workspace folder. It happens "
        "only if the user allows it.";
    static constexpr const char* AgExecuteCode =
        "Runs code or a command on the local Windows machine now and returns its exit code, stdout and stderr. "
        "It does not save the code: to create a file, use write_file. To run a saved file, give the command that "
        "runs it, such as: python hello.py. Languages: python, powershell, cmd. It runs in the workspace folder. "
        "Limits: 10 s, 512 MB, no stdin, output capped at 16 KB per stream. Code that deletes or "
        "writes files, installs software, changes settings or uses the network runs only if the user allows it.";
    static constexpr const char* AgSearchKnowledgeBase =
        "Searches all the documents the user saved and returns the few passages that best match, "
        "each with its document name and page. Use it for questions about facts, people, events or the user's "
        "documents, before search_internet unless the user asked for the internet. Not for creating or running "
        "files, and not for greetings or small talk.";
    static constexpr const char* AgSearchInternet =
        "Searches the web and returns the best results: title, address, date when known, and the text of the top "
        "pages that is about the query. Pages can be old: check the date before calling a value current. Call it "
        "directly when the user asks to search the internet, the web, online or Wikipedia; otherwise only after "
        "search_knowledge_base found nothing on the subject. Not for creating or running files.";
    /*
     * The screen, mouse and keyboard tools (agent/AgentScreenBridge.hpp), for a model with vision, given only when
     * a front end registers them. Not in settings.txt yet.
     */
    static constexpr const char* AgScreenshot =
        "Shows the user's screen now, as a picture. Call it before any other screen tool, and again whenever you "
        "are not sure what the screen shows. Positions on it go from x 0 (left edge) to 1000 (right edge) and y 0 "
        "(top edge) to 1000 (bottom edge), whatever the picture's size. The mouse pointer is not drawn: the text "
        "gives its position.";
    static constexpr const char* AgClick =
        "Clicks on the user's screen at x, y, positions from 0 to 1000 on the last screenshot, and returns the "
        "screen after it. button: left (the default), right for a context menu, middle. clicks: 2 to double-click "
        "(open a file, select a word), 3 to select a line. It clicks for real, with the user's rights.";
    static constexpr const char* AgMoveMouse =
        "Moves the mouse pointer to x, y, positions from 0 to 1000 on the last screenshot, without clicking, and "
        "returns the screen after it: to show a tooltip, or open a menu that opens when the pointer is over it.";
    static constexpr const char* AgDrag =
        "Holds the left button down at x, y, moves to to_x, to_y and lets go, positions from 0 to 1000 on the "
        "last screenshot, and returns the screen after it: to move a window, a file or a slider, or select text.";
    static constexpr const char* AgScroll =
        "Turns the mouse wheel over x, y, a position from 0 to 1000 on the last screenshot, and returns the screen "
        "after it. direction: up or down. amount: wheel notches, 3 by default, a few lines each.";
    static constexpr const char* AgTypeText =
        "Types text on the user's keyboard, in any language, into the window in front where its text cursor is, "
        "and returns the screen after it. Click the field first. A line break in the text presses Enter, which "
        "can send a form or run a command.";
    static constexpr const char* AgPressKeys =
        "Presses keys on the user's keyboard in the window in front, one key or several held together, and "
        "returns the screen after it. keys: names joined by +, such as enter, tab, esc, backspace, delete, up, "
        "down, pagedown, home, f5, ctrl+c, ctrl+v, ctrl+s, alt+tab, shift+tab, win. count: how many times, 1 by "
        "default.";
    /*
     * The microphone tool (agent/AgentVoiceBridge.hpp), for a user who talks instead of typing, given only when a
     * front end registers it. Not in settings.txt yet.
     */
    static constexpr const char* AgListen =
        "Asks the user a question and listens to the answer they say into the microphone, for a user who talks "
        "instead of typing. question: what to ask; it is shown to them before listening. Returns their words as "
        "Windows heard them, so a word can be wrong: check what matters before acting on it. Call it only when you "
        "cannot go on without their answer.";

    // Autonomous mode only.
    static constexpr const char* AgFinish =
        "Ends the task. Call it once, when the goal is done or cannot be done. The summary is all the user "
        "reads: put the result itself in it and what was done.";
};

#pragma once

/*
 * AgentSearchAction - the words that make a message ask for a search. ChatAgentConfig (AgentConfig.hpp) starts
 * its internet_words, words_before_web and search_words settings from them, and settings.txt can replace any of
 * them.
 *
 * NOTE: every field is static constexpr, so no instance is needed: AgentSearchAction::SearchWords works
 * anywhere, in static functions too.
 */
struct AgentSearchAction {
    // A message with one of these words asks for the internet, which is then searched before the knowledge base.
    static constexpr const char* InternetWords[] = {"internet", "online", "wikipedia", "google", "web"};

    // NOTE: "web" alone is too common ("web app"): it counts only after one of these ("the web", "na web").
    static constexpr const char* WordsBeforeWeb[] = {"the", "on", "na", "da", "pela"};

    /*
     * A file task (AgentFileAction.hpp) leaves the search tools out, unless the message also has one of these
     * words, or asks for the internet (InternetWords): then it needs a search too, and the search tools stay.
     *
     * WARNING: do not add "documents": it is in paths (C:\Users\me\Documents), so every file task there would
     * keep the search tools.
     */
    static constexpr const char* SearchWords[] = {
        "search", "knowledge", "pesquise", "pesquisar", "pesquisa", "busque", "buscar", "procure", "procurar",
        "conhecimento"};
};

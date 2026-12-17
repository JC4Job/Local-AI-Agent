#pragma once

/*
 * AgentFileAction - the words that make a message a file task. ChatAgentConfig (AgentConfig.hpp) starts its
 * file_task_actions, file_task_objects and file_delete_actions settings from them, and settings.txt can replace
 * any of them.
 *
 * NOTE: every field is static constexpr, so no instance is needed: AgentFileAction::Tasks works anywhere, in
 * static functions too.
 */
struct AgentFileAction {
    /*
     * File tasks: a message with a word from each of these two lists asks to create, save or run a file
     * ("create a python script in C:\tools", "crie um arquivo na pasta"). The search tools are left out for it
     * (in a task, for the whole run), unless the message also asks for a search (AgentSearchAction.hpp). An
     * empty list turns this off.
     *
     * WARNING: a small model cannot control these operations by itself. Given the search tools, it searches
     * the knowledge base, then the internet, before doing anything; without them it goes straight to
     * write_file and execute_code.
     */
    static constexpr const char* Tasks[] = {
        // Create / Write / Edit
        "create", "write", "save", "make", "generate", "edit", "modify", "append", "mkdir",
        "crie", "criar", "cria", "escreva", "escrever", "salve", "salvar", "gere", "gerar", "faça", "fazer",
        "edite", "editar", "modifique", "modificar", "adicione", "adicionar",
        // Delete / Remove / Clean
        "delete", "remove", "erase", "del", "rm", "rmdir", "clean", "clear", "wipe",
        "delete", "deletar", "apague", "apagar", "apaga", "exclua", "excluir", "exclui", "remova", "remover", "limpe", "limpar",
        // Move / Rename / Copy / Read / List
        "move", "rename", "copy", "list", "read", "show", "open", "run", "execute",
        "mova", "mover", "renomeie", "renomear", "copie", "copiar", "liste", "listar", "leia", "ler", "mostre", "mostrar", "abra", "abrir", "rode", "rodar", "executar"};

    static constexpr const char* TaskObjects[] = {
        // Files & Folders
        "file", "files", "folder", "folders", "directory", "directories", "dir", "path", "workspace",
        "arquivo", "arquivos", "pasta", "pastas", "diretório", "diretorio", "diretórios", "diretorios", "caminho",
        // Code & Scripts
        "script", "scripts", "program", "programa", "code", "código", "codigo",
        // Common Extensions
        "py", "ps1", "bat", "cmd", "sh", "txt", "md", "csv", "json", "xml", "yaml", "yml", "log", "ini", "cfg", "cpp", "h", "hpp", "js", "ts", "html", "css"};

    /*
     * A message with one of these words asks to delete a file. In such a message (in a task, for the whole run)
     * write_file refuses to empty a file that exists and tells the model to call delete_file instead.
     *
     * WARNING: asked to delete a file, a small model "deletes" it with write_file and no content, which only
     * empties it, then says it is gone. This list is what stops that.
     *
     * NOTE: "clean", "clear" and "limpe" are left out on purpose: emptying a file is what they ask.
     */
    static constexpr const char* DeleteActions[] = {
        "delete", "remove", "erase", "del", "rm", "rmdir", "wipe",
        "deletar", "apague", "apagar", "apaga", "exclua", "excluir", "exclui", "remova", "remover"};
};

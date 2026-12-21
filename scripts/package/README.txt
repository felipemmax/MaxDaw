MaxDaw - the agent-first DAW
https://github.com/felipemmax/MaxDaw

=== English ===

Start
  Double-click MaxDaw-App.exe. That is the whole program; nothing to install.
  Windows may show "Windows protected your PC" because the program is not signed:
  click "More info" -> "Run anyway".

Try the demo
  File -> Open project..., and pick the folder examples\demo.

Use it with an AI agent (MCP)
  Point your MCP client at maxdaw.exe with the argument "mcp", for example:
    claude mcp add maxdaw -- "C:\path\to\this\folder\maxdaw.exe" mcp
  Claude Desktop / Cursor config:
    { "mcpServers": { "maxdaw": { "command": "C:/path/to/this/folder/maxdaw.exe", "args": ["mcp"] } } }

Command line
  maxdaw help                 list the commands (docs\COMMANDS.md has all of them)
  maxdaw host start --gui     open the window on the project the agent is using

Files
  MaxDaw-App.exe    the app (same program as maxdaw-host.exe)
  maxdaw-host.exe   the app under the name the command line starts - keep it here
  maxdaw.exe        command line and MCP server
  CHANGELOG.md      what changed in each version

Updates
  New versions: https://github.com/felipemmax/MaxDaw/releases
  To be told about them, click "Watch -> Custom -> Releases" on the GitHub page.
  To update, replace this folder with the new one; your projects and settings live
  elsewhere (%USERPROFILE%\.maxdaw and your project folders).

License: GNU AGPL-3.0 (LICENSE.txt). Built with JUCE.

=== Portugues ===

Abrir
  De dois cliques em MaxDaw-App.exe. E o programa inteiro; nao precisa instalar.
  O Windows pode mostrar "O Windows protegeu o computador" porque o programa nao e
  assinado: clique em "Mais informacoes" -> "Executar assim mesmo".

Experimente o demo
  File -> Open project... e escolha a pasta examples\demo.

Usar com um agente de IA (MCP)
  Configure o cliente MCP para rodar maxdaw.exe com o argumento "mcp", por exemplo:
    claude mcp add maxdaw -- "C:\caminho\desta\pasta\maxdaw.exe" mcp

Atualizacoes
  Novas versoes: https://github.com/felipemmax/MaxDaw/releases
  Para ser avisado, clique em "Watch -> Custom -> Releases" na pagina do GitHub.
  Para atualizar, troque esta pasta pela nova; seus projetos e configuracoes ficam
  em outro lugar (%USERPROFILE%\.maxdaw e as pastas dos seus projetos).

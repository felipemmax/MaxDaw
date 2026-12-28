MaxDaw - the agent-first DAW
https://github.com/felipemmax/MaxDaw

=== English ===

Start
  Double-click MaxDaw-App.exe. That is the whole program; nothing to install.
  Windows may show "Windows protected your PC" because the program is not signed:
  click "More info" -> "Run anyway".

Open a project
  Every project you save has "Open in MaxDaw.exe" in its folder: double-click it.
  You can also drop a project folder on MaxDaw-App.exe, or use File -> Open project...
  A project that is open already, also by your AI agent, comes up in the same window.
  "Open in MaxDaw.exe" looks for the MaxDaw of this computer. If it does not find it
  (new computer, MaxDaw moved), open MaxDaw-App.exe once and try again.

Audio and versions
  File -> Media folder... chooses where recordings and exports are kept: best a separate
  SSD with free space. Without one they stay in the project folder.
  File -> Save version... keeps the project under a message, Versions... goes back to it.
  Versions need Git (https://git-scm.com); audio never goes into them.
  While audio is exported nothing can be edited; Cancel leaves the older file as it was.

Try the demo
  Open MaxDaw-App.exe once, then double-click "Open in MaxDaw.exe" in examples\demo.

Use it with an AI agent (MCP)
  Point your MCP client at maxdaw.exe with the argument "mcp", for example:
    claude mcp add maxdaw -- "C:\path\to\this\folder\maxdaw.exe" mcp
  Claude Desktop / Cursor config:
    { "mcpServers": { "maxdaw": { "command": "C:/path/to/this/folder/maxdaw.exe", "args": ["mcp"] } } }

Follow your agent while it works: MaxDaw Live
  This window opens by itself when an agent begins to work without a window on screen;
  or open it with View -> Follow the agents (MaxDaw Live). It shows the song, a line for each
  instrument, and what the agent does and why. The large button plays the song so far; on
  each line M mutes, S lets you hear it alone among the others, and the arrow plays it by
  itself. "Live" plays each recording while the agent makes it. "Send" tells the agent
  something while it works, and "Stop and send" makes it stop and read. None of it disturbs
  the agent's MaxDaw.
  Closed it? "Options -> Icon on the desktop" in that window (or maxdaw live.shortcut) gives
  you an icon that opens it at any time. The window can also be pinned to the taskbar.

Command line
  maxdaw help                 list the commands (docs\COMMANDS.md has all of them)
  maxdaw open <folder>        show a project in a window, as a double-click does
  maxdaw live                 open MaxDaw Live
  maxdaw live.shortcut        put an icon for it on the desktop
  maxdaw host list            which MaxDaws are running, and with which projects
  maxdaw project.prepare --dir <folder> --recursive
                              give older projects their "Open in MaxDaw.exe"

Files
  MaxDaw-App.exe    the app (same program as maxdaw-host.exe)
  maxdaw-host.exe   the app under the name the command line starts - keep it here
  maxdaw.exe        command line and MCP server
  maxdaw-open.exe   what is copied into project folders as "Open in MaxDaw.exe" - keep it here
  CHANGELOG.md      what changed in each version

Updates
  New versions: https://github.com/felipemmax/MaxDaw/releases
  To be told about them, click "Watch -> Custom -> Releases" on the GitHub page.
  To update, replace this folder with the new one; your projects and settings live
  elsewhere (%USERPROFILE%\.maxdaw and your project folders). Then open the new
  MaxDaw-App.exe once: "Open in MaxDaw.exe" and the icon of MaxDaw Live start the MaxDaw
  you opened last.
  A MaxDaw Live window that is open stays the old one: close it and open it again with
  its icon or View -> Follow the agents (MaxDaw Live). Once closed, it does not come back by
  itself for 12 hours.

License: GNU AGPL-3.0 (LICENSE.txt). Built with JUCE.

=== Portugues ===

Abrir
  De dois cliques em MaxDaw-App.exe. E o programa inteiro; nao precisa instalar.
  O Windows pode mostrar "O Windows protegeu o computador" porque o programa nao e
  assinado: clique em "Mais informacoes" -> "Executar assim mesmo".

Abrir um projeto
  Todo projeto salvo tem "Open in MaxDaw.exe" na pasta dele: de dois cliques nele.
  Voce tambem pode arrastar a pasta do projeto e soltar em MaxDaw-App.exe, ou usar
  File -> Open project...
  Um projeto que ja esta aberto, mesmo pelo seu agente de IA, aparece na mesma janela.
  O "Open in MaxDaw.exe" procura o MaxDaw deste computador. Se ele nao achar (computador
  novo, MaxDaw em outra pasta), abra o MaxDaw-App.exe uma vez e tente de novo.

Audio e versoes
  File -> Media folder... escolhe onde ficam as gravacoes e as exportacoes: de preferencia
  um SSD separado e com espaco livre. Sem ela, ficam na pasta do projeto.
  File -> Save version... guarda o projeto com uma mensagem, Versions... volta para ele.
  As versoes precisam do Git (https://git-scm.com); o audio nunca entra nelas.
  Durante a exportacao nada pode ser editado; Cancel deixa o arquivo anterior como estava.

Experimente o demo
  Abra o MaxDaw-App.exe uma vez e de dois cliques em "Open in MaxDaw.exe", na pasta
  examples\demo.

Usar com um agente de IA (MCP)
  Configure o cliente MCP para rodar maxdaw.exe com o argumento "mcp", por exemplo:
    claude mcp add maxdaw -- "C:\caminho\desta\pasta\maxdaw.exe" mcp

Acompanhar o agente enquanto ele trabalha: MaxDaw Live
  Esta janela abre sozinha quando um agente comeca a trabalhar sem janela na tela; ou abra
  em View -> Follow the agents (MaxDaw Live). Ela mostra a musica, uma linha para cada
  instrumento, e o que o agente faz e por que. O botao grande toca a musica como esta
  ficando; em cada linha, M silencia, S deixa so ela entre as outras, e a seta toca aquele
  instrumento sozinho. "Ao vivo" toca cada gravacao enquanto o agente a faz. "Enviar" fala
  com o agente durante o trabalho, e "Parar e enviar" faz o agente parar e ler. Nada disso
  atrapalha o MaxDaw do agente.
  Fechou a janela? "Opcoes -> Icone na area de trabalho", nela (ou maxdaw live.shortcut), cria
  um icone que a abre quando voce quiser. A janela tambem pode ser fixada na barra de tarefas.

Atualizacoes
  Novas versoes: https://github.com/felipemmax/MaxDaw/releases
  Para ser avisado, clique em "Watch -> Custom -> Releases" na pagina do GitHub.
  Para atualizar, troque esta pasta pela nova; seus projetos e configuracoes ficam
  em outro lugar (%USERPROFILE%\.maxdaw e as pastas dos seus projetos). Depois abra uma vez
  o MaxDaw-App.exe novo: o "Open in MaxDaw.exe" e o icone do MaxDaw Live usam o ultimo
  MaxDaw que voce abriu.
  Uma janela do MaxDaw Live que ja esta aberta continua sendo a antiga: feche-a e abra de
  novo pelo icone dela ou em View -> Follow the agents (MaxDaw Live). Depois de fechada, ela
  nao volta sozinha por 12 horas.

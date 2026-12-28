<p align="center">
  <img src="assets/banner.svg" alt="MaxDaw — a DAW feita para agentes" width="100%">
</p>

<p align="center">
  <a href="https://github.com/felipemmax/MaxDaw/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/felipemmax/MaxDaw/actions/workflows/ci.yml/badge.svg"></a>
  <a href="LICENSE"><img alt="Licença: AGPL-3.0" src="https://img.shields.io/badge/licen%C3%A7a-AGPL--3.0-4f9dde"></a>
  <img alt="C++20" src="https://img.shields.io/badge/C%2B%2B-20-8f6cf2">
  <img alt="JUCE 8" src="https://img.shields.io/badge/JUCE-8-72dcf7">
  <img alt="Plataforma: Windows" src="https://img.shields.io/badge/plataforma-Windows-555">
  <a href="https://github.com/felipemmax/MaxDaw/releases/latest"><img alt="Última versão" src="https://img.shields.io/github/v/release/felipemmax/MaxDaw?color=4f9dde&label=download"></a>
</p>

<p align="center">
  <a href="README.md">English</a> · <b>Português</b>
</p>

O **MaxDaw** é uma estação de trabalho de áudio digital (DAW) feita para agentes de IA e
para as pessoas que trabalham com eles. Tudo o que a DAW faz é um **comando** de um único
registro, e os mesmos comandos estão disponíveis na **linha de comando**, num **servidor MCP**
e na **interface gráfica**. O agente compõe, arranja e mixa; você assiste, ajusta e toca
junto — no mesmo projeto, ao mesmo tempo.

![Tela de arranjo do MaxDaw com o mixer](docs/images/screenshot-mixer.png)

## Por quê

DAWs são feitas para mouse e ouvidos. Agentes não têm nenhum dos dois: têm texto e não
escutam. O MaxDaw foi desenhado em torno disso:

- **Um registro de comandos.** Nenhum recurso existe só na interface. Arrastar algo na
  janela e uma linha enviada por um agente são o mesmo comando, com o mesmo desfazer.
- **Econômico em tokens.** Ids curtos e estáveis (`t1`, `c4`, `p2`), uma notação de notas
  compacta, respostas JSON enxutas e erros com uma `hint` do que tentar em seguida.
- **Agentes não escutam, então o MaxDaw mede.** O render offline devolve pico, RMS, LUFS,
  equilíbrio de espectro, largura estéreo, clipping e silêncio, por faixa; também desenha
  formas de onda, espectrogramas, piano rolls e capturas da janela para o agente ler.
- **Projeto em texto.** Um projeto é uma pasta com um `project.json` legível, pronta para o Git.
  O áudio fica fora dela, numa pasta de mídia no disco que você escolher.
- **Sem janela e determinístico.** Tudo funciona sem interface e sem placa de som; o mesmo
  projeto sempre gera o mesmo áudio.

## Recursos

| | |
|---|---|
| **Composição** | Clipes MIDI, notação de texto para notas, acordes e bateria, quantização, humanização, transposição, edição de velocity e CC, ajudantes de teoria musical (escalas, acordes, bateria GM) |
| **Som** | Sintetizador, bateria e sampler internos com biblioteca de timbres prontos; efeitos internos (EQ, compressor, limiter, reverb, delay, chorus, ganho); plugins VST3 e VST2 (o VST2 usa os cabeçalhos abertos do FST e pode ser desligado na compilação) com scan, parâmetros, presets e janelas de edição; timbres de samplers como Kontakt e BBC Symphony Orchestra configurados uma vez e reaproveitados pelo nome |
| **Mixagem** | Volume, pan, mute/solo, sends, sidechain, saídas separadas por plugin, master, automação, marcadores, mapas de andamento e compasso |
| **Áudio** | Reprodução e gravação em tempo real, escolha de dispositivos de áudio e MIDI, metrônomo, importação/exportação MIDI |
| **Render e análise** | Exportação offline para WAV/FLAC com stems; loudness, true peak, espectro, estéreo e nível de cada faixa; espera os samplers terminarem de carregar antes de tocar e avisa quando um instrumento ou uma nota não soou; um cartão mostra o progresso enquanto o MaxDaw fica bloqueado, seja quem for que começou a exportação, então o arquivo é exatamente o projeto que você está vendo |
| **Projetos** | Dois cliques em `Open in MaxDaw.exe`, na pasta do projeto, abrem o projeto; versões com mensagem, guardadas no Git, e volta para qualquer uma delas; áudio, exportações e exportações antigas numa pasta de mídia, de preferência num SSD separado |
| **Colaboração** | Comentários presos a um ponto exato — o projeto, um trecho de compassos, uma faixa, um clipe, algumas notas ou um parâmetro de plugin —, com respostas, perguntas e resoluções; o agente trata os comentários como uma fila de tarefas e você vê cada edição dele na hora |
| **MaxDaw Live** | Uma janela para acompanhar os agentes enquanto eles compõem e gravam: o andamento, as notas e as gravações na hora em que são feitas; dá para ouvir como a música está ficando sem atrapalhar ninguém e dizer o que mudar durante o trabalho |
| **Interface** | Arranjo, piano roll com velocity, mixer, painel de comentários — todos usando os mesmos comandos |
| **Agentes** | CLI com entrada/saída JSON e códigos de saída claros, servidor MCP, `batch` atômico, desfazer/refazer, visão geral do projeto numa chamada, progresso de comandos longos, capturas da janela |

![Piano roll do MaxDaw](docs/images/screenshot-pianoroll.png)

> **Estado: desenvolvimento inicial (0.1).** Modelo, registro de comandos, CLI, servidor MCP,
> motor de áudio, instrumentos internos, plugins, render e as telas principais funcionam.
> Espere arestas e mudanças incompatíveis. Por enquanto só Windows.

## Download (só quero usar)

1. Entre na **[última versão](https://github.com/felipemmax/MaxDaw/releases/latest)** e
   baixe `MaxDaw-<versão>-windows-x64.zip`.
2. Descompacte onde quiser (Área de Trabalho, `C:\Programas\MaxDaw`, um pendrive…).
3. Dê dois cliques em **`MaxDaw-App.exe`**. Não precisa instalar nada.

Windows 10/11, x64. Na primeira vez o Windows SmartScreen pode avisar que o programa não é
assinado: clique em *Mais informações → Executar assim mesmo*. O zip também traz o
`maxdaw.exe` (linha de comando e MCP), o projeto demo e um `README.txt` curto. Para
atualizar, troque a pasta pela nova; seus projetos e configurações ficam em outro lugar.

## Compilar a partir do código

**Requisitos**

- Windows 10/11, x64
- [Visual Studio 2022](https://visualstudio.microsoft.com/pt-br/vs/) com a carga de trabalho
  **Desenvolvimento para desktop com C++** (inclui CMake e Ninja)
- Git e PowerShell 7 (`pwsh`) ou Windows PowerShell
- Cerca de 2 GB de disco para dependências e build

**Compilar**

```powershell
git clone https://github.com/felipemmax/MaxDaw.git
cd MaxDaw
scripts/build.ps1        # na primeira vez baixa JUCE, nlohmann_json e Catch2 para .deps/
scripts/test.ps1         # opcional: roda os testes
```

Os executáveis ficam em `build/bin`:

| Executável | O que é |
|---|---|
| `maxdaw-host.exe` | Dono do projeto, do motor de áudio, dos plugins e da janela. É iniciado sozinho quando preciso. |
| `maxdaw.exe` | Cliente leve: a CLI e o servidor MCP. Conversa com o host por JSON-RPC local. |
| `maxdaw-open.exe` | Copiado para a pasta de cada projeto como `Open in MaxDaw.exe`. Deixe-o ao lado do `maxdaw-host.exe`. |

Coloque `build/bin` no `PATH` para usar `maxdaw` de qualquer pasta. Para gerar o mesmo zip
portátil da página de Releases: `scripts/build.ps1 -BuildDir build-release -Config Release
-StaticRuntime` e depois `scripts/package.ps1`.

## Sua primeira música em dois minutos

```powershell
maxdaw project.new --name Primeira --bpm 100 --dir C:/Musica/Primeira

maxdaw track.add --name Teclas                                # -> {"id":"t1",...}
maxdaw track.setInstrument --track t1 --instrument "Warm Pad"
maxdaw clip.write --track t1 --notes "[C4 E4 G4]:w | [A3 C4 E4] | [F3 A3 C4] | [G3 B3 D4]"

maxdaw track.add --name Bateria                               # use o id devolvido
maxdaw track.setInstrument --track <id> --instrument "Deep 808"
maxdaw clip.write --track <id> --notes "(kick:e hh snare hh)*8"

maxdaw fx.add --track t1 --plugin builtin:reverb
maxdaw project.overview --text      # o projeto inteiro em poucas linhas
maxdaw render                       # -> renders/Primeira.wav, com loudness e equilíbrio
maxdaw host start --gui             # abre a janela no mesmo projeto
maxdaw project.save                 # daqui em diante: dois cliques em "Open in MaxDaw.exe", na pasta do projeto
```

Ids como `t1` ou `c4` voltam em toda resposta e nunca são reaproveitados; use sempre o id
que o comando devolveu. `maxdaw instrument.list --tag bass` mostra os timbres,
`maxdaw help` lista todos os comandos e [`docs/COMMANDS.md`](docs/COMMANDS.md) é a
referência completa.

### Notação de notas em um minuto

```text
C4:q E4 G4        notas: altura + duração (w h q e s t); a duração se mantém
[C4 E4 G4]:h      um acorde
r:e               uma pausa
C4:q!mf           velocity (!1..!127 ou ppp..fff)
(kick:e hh)*4     repete um grupo; bateria: kick snare hh ohh clap crash ride ...
|                 barra de compasso (conferida com a fórmula de compasso)
```

`maxdaw help clip.write` tem a gramática completa.

## Seus projetos, o áudio e as versões

- **Abra um projeto** com dois cliques em **`Open in MaxDaw.exe`**, na pasta dele; todo salvamento
  deixa o arquivo lá. Você também pode soltar a pasta em cima do `MaxDaw-App.exe`. Um projeto que
  já está aberto, mesmo pelo seu agente, aparece na mesma janela. Num computador novo, abra o MaxDaw
  uma vez antes, para o atalho saber onde ele está. Projetos feitos numa versão anterior ganham o
  deles, a coleção inteira de uma vez, com `maxdaw project.prepare --dir C:/Musica --recursive`.
- **Escolha onde o áudio fica**: *File > Media folder...* mostra seus discos e recomenda um, de
  preferência um SSD separado e com espaço livre. As gravações, as exportações e as exportações
  antigas de todos os projetos vão para lá, e *Move this project's audio there* leva junto o que o
  projeto já tem. Sem uma pasta de mídia, elas ficam na pasta do projeto.
- **Guarde versões**: *File > Save version...* (Ctrl+Alt+S) guarda notas, timbres, mixagem e
  comentários com uma mensagem, e *Versions...* volta para qualquer uma delas. São commits comuns
  do Git, num repositório do próprio projeto ou naquele em que a pasta já está (um só para todas as
  suas músicas também funciona). O áudio nunca entra nos commits e nada é enviado para a internet.
  Precisa do [Git](https://git-scm.com); o resto do MaxDaw funciona sem ele.
- **Exportar áudio** (Ctrl+Alt+R): o cartão mostra o andamento e nada pode ser editado até o fim;
  *Cancel* deixa o arquivo anterior como estava, e *Keep the previous version* move esse arquivo
  para a pasta `history`, na pasta de mídia.

Seu agente também sabe de tudo isso e faz o mesmo com os comandos (`media.info`, `version.save`,
`maxdaw open`, `render.status`...).

## Usando com um agente de IA (MCP)

`maxdaw mcp` é um servidor MCP via stdio com seis ferramentas: `maxdaw_overview`,
`maxdaw_help`, `maxdaw_run`, `maxdaw_comments`, `maxdaw_write_notes` e `maxdaw_render`.
O [`docs/MCP.md`](docs/MCP.md) traz a configuração exata para Claude Code, Claude Desktop,
Codex CLI, Cursor, VS Code com Copilot e Gemini CLI, e uma sessão de exemplo.

**Claude Code**

```powershell
claude mcp add maxdaw -- C:/caminho/para/MaxDaw/build/bin/maxdaw.exe mcp
```

**Claude Desktop, Cursor e outros clientes MCP** — na configuração MCP do cliente:

```json
{
  "mcpServers": {
    "maxdaw": {
      "command": "C:/caminho/para/MaxDaw/build/bin/maxdaw.exe",
      "args": ["mcp"]
    }
  }
}
```

Depois é só pedir: *"Faça um loop lo-fi de 16 compassos a 82 bpm com acordes de Rhodes,
um sub grave e uma bateria empoeirada, renderize e me diga se a mixagem está equilibrada."*
Rode `maxdaw host start --gui` para ver o agente trabalhando e editar junto.

Para pedir uma mudança num ponto exato, selecione o trecho na janela e aperte
**Ctrl+Alt+M** (*Add comment*): "fill mais agressivo" na bateria nos compassos 5-6,
"voicing embolado" em duas notas. O agente lê os comentários abertos, faz o trabalho e
resolve cada um com uma frase dizendo o que mudou; quando precisa de uma decisão sua, ele
pergunta com um comentário marcado como pergunta. Veja o
[`docs/COLLABORATION.md`](docs/COLLABORATION.md).

Agentes que preferem o terminal podem usar a CLI direto: o stdout é o resultado JSON, erros
vão para o stderr como `{"error":{"code","message","hint"}}` (e o que você diz no MaxDaw Live,
como `{"human":...}`), e o código de saída é 0 ok, 1 comando falhou, 2 uso incorreto,
3 host inacessível. `maxdaw batch` roda vários comandos como um único passo de desfazer. Todo
agente, seja qual for a ferramenta, começa pelo [`AGENTS.md`](AGENTS.md).

### Acompanhe o agente enquanto ele trabalha: MaxDaw Live

Muitas vezes os agentes trabalham fora da sua vista, em vários MaxDaws sem janela ao mesmo tempo. O
**MaxDaw Live** mostra tudo num lugar só, e nada do que você faz nele atrasa o trabalho:

- **Veja** a música e, abaixo dela, uma linha para cada instrumento, seja qual for o MaxDaw que trabalha
  nele: o que está sendo escrito e gravado e em que ponto está; e, num lugar só, o que o agente faz, por
  quê e o que vem depois.
- **Ouvir a música**: a mixagem mais nova ou as partes juntas. *M* silencia um instrumento, *S* deixa só
  ele entre as linhas, a seta toca aquele instrumento sozinho; um clique na onda vai para aquele ponto.
- **Ao vivo** toca cada gravação enquanto o agente a faz, sozinha ou *Com a música*; começa desligado.
- **Fale com o agente**: escreva no campo de baixo e clique em *Enviar*. Ele recebe a mensagem no
  próximo comando e pode responder. *Parar e enviar* também interrompe a gravação em andamento, e o
  agente só continua depois de ler o que você escreveu; sem nada escrito, ele para e espera você falar.
  Para dizer de quais compassos está falando, arraste o mouse sobre as notas antes.

A janela abre sozinha quando um agente começa a trabalhar sem nenhuma janela na tela (dá para desligar
isso em *Opções*; se você fechar, ela fica fechada por 12 horas). Para abrir quando quiser, tenha um
ícone dela: *Opções > Ícone na área de trabalho*, ou `maxdaw live.shortcut`, ou peça ao seu agente. Dois
cliques nele trazem a janela de volta, e dá para fixar a janela na barra de tarefas. *View > Follow the
agents (MaxDaw Live)*, numa janela do MaxDaw, e `maxdaw live` também abrem. Ela fala português num
Windows em português e inglês nos outros.

## Host e dados

- Um host cuida de um projeto aberto. A CLI inicia um host sem janela quando nenhum está
  rodando; `maxdaw host start --gui` mostra a janela desse mesmo host.
- `maxdaw host stop --save` (ou `--discard`) encerra. Um agente precisa de `--discard` enquanto a
  pessoa trabalha na janela dele.
- Os dados (configurações, cache de plugins, biblioteca de instrumentos, instâncias) ficam em
  `%USERPROFILE%\.maxdaw`; defina `MAXDAW_DATA_DIR` para usar outra pasta. `MAXDAW_MEDIA_DIR` define
  a pasta de mídia no lugar da janela. O que o MaxDaw Live mostra fica em `%USERPROFILE%\.maxdaw\live`,
  com cópias das gravações; ele mesmo faz a limpeza (cerca de uma semana, no máximo 2 GB
  de gravações e 4 GB de partes e mixagens que os agentes entregam).
- Vários hosts podem rodar lado a lado com `--instance <nome>`; `maxdaw host list` mostra quais são
  e os projetos deles.
- `examples/demo` é um projeto pequeno: `maxdaw project.open --dir examples/demo`.

## Documentação

| Documento | Para quê |
|---|---|
| [`AGENTS.md`](AGENTS.md) | Ponto de partida de todo agente (e um começo rápido para pessoas): usar o MaxDaw ou desenvolvê-lo |
| [`docs/AGENT-GUIDE.md`](docs/AGENT-GUIDE.md) | Compor com o MaxDaw como agente: fluxo de trabalho, pasta de mídia e versões, notação, instrumentos, mixagem por medição, trabalhar enquanto a pessoa acompanha |
| [`docs/COLLABORATION.md`](docs/COLLABORATION.md) | Comentários entre a pessoa e os agentes, passo a passo; como conversar durante o trabalho |
| [`docs/MCP.md`](docs/MCP.md) | Como conectar clientes MCP, as ferramentas, uma sessão de exemplo |
| [`docs/COMMANDS.md`](docs/COMMANDS.md) | Todos os comandos, parâmetros e exemplos (gerado) |
| [`docs/DEVELOPING.md`](docs/DEVELOPING.md) | Mexer no MaxDaw: comandos, dispositivos, interface, testes, threads, versões |
| [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) | Processos, RPC, modelo, threads, desfazer — o contrato |
| [`CONTRIBUTING.md`](CONTRIBUTING.md) | Como contribuir |
| [`CHANGELOG.md`](CHANGELOG.md) | O que mudou em cada versão |

A documentação técnica está em inglês.

## Acompanhando as atualizações

- O **[CHANGELOG.md](CHANGELOG.md)** lista o que mudou em cada versão; cada
  [release](https://github.com/felipemmax/MaxDaw/releases) mostra a sua parte como notas.
- **Receber aviso:** na página do repositório clique em **Watch → Custom → Releases**; o
  GitHub avisa (por e-mail ou nas notificações) sempre que sair uma versão nova.
- **Leitor de feeds (RSS):** assine <https://github.com/felipemmax/MaxDaw/releases.atom>.
- **Toda mudança, não só versões:** <https://github.com/felipemmax/MaxDaw/commits/main.atom>.

## Próximos passos

- Builds para macOS e Linux
- Instalador e assinatura de código
- Edição de clipes de áudio (warp, fades, comping)
- Mais instrumentos e efeitos internos
- Suporte a plugins CLAP

Ideias e bugs são bem-vindos nas [Issues](https://github.com/felipemmax/MaxDaw/issues).

## Licença

O MaxDaw é software livre sob a [GNU Affero General Public License v3.0](LICENSE).
Usa o [JUCE](https://juce.com) sob a opção AGPLv3. Dependências:
[nlohmann/json](https://github.com/nlohmann/json) (MIT),
[Catch2](https://github.com/catchorg/Catch2) (BSL-1.0, só nos testes) e, para hospedar
plugins VST2, o [FST](https://git.iem.at/zmoelnig/FST) (GPL-3.0 ou posterior). Detalhes em
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

VST é marca registrada da Steinberg Media Technologies GmbH.

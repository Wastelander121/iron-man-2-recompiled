# Iron Man 2 Recompiled

Port nativo de Iron Man 2 (Xbox 360) para PC, com o launcher TRG.

## Jogar

1. Abra `iron_man_2.exe`.
2. No launcher, abra a aba Play.
3. Selecione a imagem ISO do seu disco, ou uma pasta com o conteúdo extraído. Arrastar o arquivo ou a pasta para a janela também funciona.
4. Aguarde a instalação. O launcher mostra o progresso e permite cancelar sem perder uma instalação anterior.
5. Quando a aba mostrar Ready to play, pressione PLAY.

O jogador não precisa de Visual Studio, CMake, LLVM, SDK, Python, PowerShell nem de nenhuma ferramenta de extração. Nenhum arquivo do jogo acompanha este projeto. O instalador copia os arquivos para a pasta `game` ao lado do executável e só aceita a versão suportada: Title ID 53450836, Media ID 2DF670B9, versão 0.0.0.1. Configurações, saves e logs ficam em `user_data` e `logs` e sobrevivem a uma reinstalação.

Play permanece bloqueado enquanto o executável não contiver o código do jogo recompilado e verificado.

### Launcher

As abas são Play, Display, Graphics, Gameplay, Controls, Achievements, Bug Report e About. Save ou Ctrl+S gravam as escolhas sem iniciar o jogo; PLAY grava e inicia; Enter e Start no controle iniciam somente quando Play está liberado. Tab e Shift+Tab percorrem abas, opções, links, conquistas e o PLAY; Enter ou Espaço ativam o item em foco, e Enter só inicia o jogo quando nenhum item está em foco ou quando o foco está no PLAY, respeitando o bloqueio. Esc, B ou Círculo cancelam a pergunta ou a captura de tecla aberta; as perguntas abrem em Cancel, e o foco volta ao item de origem. About abre as pastas do jogo e do usuário, mostra o arquivo de configurações, restaura as configurações do launcher após confirmação (saves, conquistas e arquivos do jogo são mantidos), liga Detailed logging, abre a pasta de logs e informa a versão do port, das bibliotecas e do runtime, além dos links do projeto, do autor e do Sponsor on GitHub. A navegação do launcher foi testada sem janela; a aparência ainda não foi validada em tela.

### Gameplay

Launcher language define o idioma do launcher (English ou Português Brasil) e Language o idioma do jogo entre os presentes no disco (inglês, francês, alemão, espanhol e italiano). Skip intro (desligado por padrão) pula somente os logos da inicialização (SEGA, CRIWARE, Havok e Marvel); cutscenes, menus e vídeos de gameplay continuam. Frame rate in title (ligado por padrão) e Render resolution in title (desligado por padrão) mostram no título da janela o FPS medido do jogo e a resolução renderizada. Frame counter mostra o FPS num canto da tela e é alternado por F2. Skip intro, o título e o contador ainda não foram validados em gameplay.

### Vídeo

A aba Display define o modo de exibição, o tamanho da janela, o monitor, o VSync e Presentation. Uma janela que não caiba na área de trabalho, por exemplo com a escala do monitor em 150%, é reduzida ao abrir o jogo sem alterar a escolha salva. Graphics card, na aba Graphics, lista as placas de vídeo disponíveis e guarda a escolhida pela identificação dela, não pela posição na lista; se ela não estiver disponível, a primeira é usada até que volte, e escolhas de versões anteriores são convertidas. Placas idênticas são distinguidas pela posição PCI no Windows e pelo UUID do dispositivo Vulkan no Linux; quando o sistema não informa esse dado, vale a ordem entre elas. Se o hardware for movido e a outra placa idêntica ocupar a posição salva, a troca não é percebida. O renderer é Direct3D 12 no Windows e Vulkan no Linux; não há escolha de renderer, porque o runtime do Windows é compilado sem Vulkan, que o SDK ReXGlue mantém desligado nessa plataforma. Render resolution, na aba Graphics, vai de 1x a 7x, o limite do renderer, e multiplica a resolução interna do jogo (1280×720) sem alterar a janela; placas que suportam menos mostram menos opções. Um 8x salvo por versões anteriores é convertido para o maior valor suportado. Internal render resolution (padrão 100% Native; 75% Performance e 50% Low-end) desenha os render targets do host com uma fração dessa resolução para aliviar GPUs mais fracas, sem alterar a janela, a proporção nem Render resolution; no Direct3D 12 os modos reduzidos usam render targets do host (RTV), salvo se outro caminho foi configurado. Ambas exigem reiniciar o jogo. A qualidade visual dos modos reduzidos ainda não foi validada em gameplay. VSync On espera o monitor; no Linux ele deixa o Vulkan só no modo FIFO, inclusive com configurações salvas por versões anteriores. Presentation escolhe entre Letterbox (padrão: mantém a proporção 16:9 com barras em telas 4:3, 16:10, 21:9 e 32:9) e Stretch (preenche a tela). O jogo renderiza somente em 16:9: True Ultrawide ainda não está disponível, e Stretch distorce a imagem. Para investigar o ultrawide, `iron_man_2_ultrawide_diagnostics = true` registra no log o back buffer, os render targets, as projeções e o canvas 2D do jogo, e `render_target_diagnostics = true` registra os render targets do host, as trocas de dono da EDRAM, viewport e scissor de cada combinação de alvos e os resolves; ambas ficam desligadas por padrão, registram cada caso distinto uma única vez até um limite e não mudam a renderização. O vblank do console continua em 60 Hz, independente do monitor e do VSync.

Frame rate (experimental), na aba Display, vale 30 (Original) por padrão. O jogo calcula o passo de cada atualização a partir do tempo medido do quadro, então a velocidade da simulação não depende do FPS entre 25 e 240 FPS; abaixo de 25 FPS o jogo limita o passo a 40 ms e fica mais lento, como no console. 60 apresenta um quadro por vblank; 90, 120, 144, 165 e 240 apresentam imediatamente e são limitados pelo launcher. As taxas acima de 30 ainda não foram validadas em gameplay: animações, física, efeitos e cenas podem se comportar de forma diferente. Com VSync On, o monitor limita o que é exibido.

### Controles

Controles Xbox funcionam sem configuração. Controles PlayStation (DualShock 4 e DualSense) e outros reconhecidos pelo SDL funcionam no jogo e no launcher, no Windows e no Linux, sem DS4Windows nem Steam Input. O jogo é para um jogador, então todos os controles conectados e o teclado comandam o jogador 1; a vibração vai só para o controle usado por último. O jogo e o launcher ignoram teclado e controle enquanto a janela está sem foco. No Windows, o launcher só recorre ao XInput se o SDL do runtime não estiver disponível. O cursor do mouse some quando um controle é usado e volta ao mover o mouse.

A aba Controls remapeia o teclado e avisa quando a tecla escolhida já é usada por outra ação. Button prompts (Auto, Xbox ou PlayStation) muda os nomes dos botões nas páginas do launcher e na sobreposição de conquistas; Auto segue o último controle usado. Os ícones de botões do próprio jogo continuam os do Xbox 360.

Um `gamecontrollerdb.txt` opcional acrescenta mapeamentos SDL para controles não reconhecidos. O arquivo é procurado em `user_data` e depois na pasta do jogo; sem ele, valem os mapeamentos internos do SDL, e nada é baixado automaticamente. A opção `hid_mappings_file` aponta para outro arquivo. Um controle não reconhecido é registrado uma vez no log com nome, GUID, VID/PID e motivo. Os controles PlayStation no launcher, vários controles simultâneos e a vibração com mais de um controle foram testados só com dispositivos virtuais e drivers simulados; ainda não foram validados com controles físicos nem em gameplay.

## Logs e diagnóstico

Cada execução grava um log em `logs`. No início, o jogo mantém as 10 sessões normais e as 10 sessões com falha mais recentes e remove as mais antigas. Um relançamento pelo launcher continua no mesmo log.

Uma falha fatal acrescenta um relatório ao log e, no Windows, grava um minidump `.dmp` ao lado dele. Falhas de inicialização ficam registradas no log. No Windows, se a janela ou o jogo parar de responder, o log recebe um relatório com as pilhas das threads. No Linux não há minidump nem relatório de congelamento.

Com Detailed logging desligado, o log guarda inicialização, avisos e erros, e continua sendo mantido. A opção `iron_man_2_discard_normal_logs` (padrão `false`) apaga, com Detailed logging desligado, o log de uma sessão encerrada normalmente. Logs com falha, congelamento ou minidump nunca são apagados por essa opção.

## Desenvolvimento

Em um terminal do Windows com Visual Studio 2022 (C++ x64 e Clang):

```powershell
.\tools\build.ps1 -Run
```

O comando executa o que estiver pendente, na ordem: SDK ReXGlue 0.10.0, runtime e plugin gráfico com a série de patches do projeto, entrada de codegen, código do jogo recompilado, compilação incremental e verificação do runtime. Nada é refeito quando seu stamp está atual. O número de jobs respeita CPU e RAM livre, e `IM2_BUILD_JOBS` ou `-Jobs` o substituem. Códigos de saída: 0 sucesso, 1 falha de configuração, compilação ou verificação, 2 pré-requisito ausente ou não suportado.

A entrada de codegen é o `default.xex` da mídia original. Informe o caminho da sua ISO uma vez em `tools\local\dev-media.txt`, ou na variável `IM2_DEV_ISO`. O arquivo local não é versionado. O `build.ps1` extrai e confere o XEX em `game\xex` quando ele falta. Esse fluxo é só do mantenedor e é independente da instalação feita pelo jogador no launcher.

## Verificações headless

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\test.ps1 -Group CrashDiagnostics
```

Os grupos `Installer`, `Icons`, `OfflineSave`, `RuntimeMemory`, `GpuStability`, `AudioXma`, `CrashDiagnostics`, `CpuRuntime`, `GpuPerformance`, `DisplayTiming`, `InputController` e `LauncherParity` usam por padrão `out\build\win-amd64-tests`, separado do build do jogo, e `-BuildDir` o substitui. O script carrega o Visual Studio com Clang, configura o diretório quando necessário e compila de forma incremental os testes do grupo antes de executá-los. Os grupos que usam o runtime também conferem o runtime instalado e copiam suas DLLs para junto dos testes.

`-Group Media -Iso <arquivo>` confere a identidade da mídia em modo somente leitura. `-Group Runtime` confere a ordem dos patches do SDK e o runtime instalado. `-Group CpuRuntime` testa relógio guest, timer queue, esperas, locks de interrupção guest, MMIO, WAIT_REG_MEM, fences e vblank no runtime instalado, recompila fixtures PowerPC com o `rexglue` instalado e confere a série de patches e as fontes geradas. `-Group GpuPerformance` testa, sem abrir janela nem dispositivo gráfico, os auxiliares de GPU do plugin instalado (escrita de registradores em bloco, constantes inalteradas, páginas válidas da memória compartilhada, tiles sujos da EDRAM e bits de stencil, memos de draw e sampler, writeback adiado de resolves e fila limitada de submissões D3D12 com fences e perda de dispositivo), os valores padrão e as fontes das opções de GPU, a série de patches e ThinLTO/PGO, e imprime microbenchmarks informativos. `-Group DisplayTiming` testa, sem abrir janela nem dispositivo gráfico, a cadência do vblank guest de 15 a 240 FPS com atrasos, stalls e sleeps, a latência de quadros do swap chain D3D12, o encaixe letterbox/pillarbox do presenter em 4:3, 16:10, 16:9, 21:9 e 32:9, os modos de apresentação Vulkan do VSync, a opção experimental de frame rate com o limitador do host, as funções recompiladas reais do callback de flip do D3D (sob o hook de frame rate) e do temporizador de quadros do jogo e as regras de aspecto, projeção (hor+ com FOV vertical fixo) e tiles de EDRAM do jogo sobre a imagem do `default.xex` em `game/analysis` (de 15 a 240 FPS, stalls e pausa; aspecto de 4:3 a 32:9), as funções observadas pelos diagnósticos de ultrawide, a independência das opções de janela, resolução, resolução interna, proporção e apresentação, os valores padrão do runtime e do plugin, a série de patches e, com os utilitários de draw do SDK, a resolução interna de 100%, 75% e 50% em escalas de 1x a 4x (tamanho da EDRAM e dos buffers de resolve escalados, viewport, scissor e meio texel, extensões, tiles e memória guest dos resolves, pitch, mips e alinhamento de texturas) e a deduplicação e sobreposição da EDRAM dos diagnósticos de render targets. `-Group InputController` testa, sem abrir janela nem acessar dispositivos reais, o remapeamento e os conflitos de teclado, a persistência das opções num diretório temporário, os nomes de botões Xbox e PlayStation, o cursor, o foco, o banco opcional de controles do SDL e o registro de dispositivos não reconhecidos, a atribuição de controles, a vibração (inclusive com vários controles) e o hotplug do InputSystem com drivers simulados, a leitura dos controles do launcher pelo SDL do runtime e a série de patches; no Linux, também navega o launcher com controles virtuais do SDL (Xbox, DualShock 4, DualSense, hotplug, vários controles, zonas mortas e precedência dos mapeamentos). Exige o checkout do TRG. `-Group LauncherParity` testa, sem abrir janela nem acessar rede, o launcher real: a ordem e os ícones das abas, a navegação por teclado, mouse e controle (ordem de foco, links, PLAY, captura de tecla e foco restaurado), o Play gate, Save, Ctrl+S, Quit e os diálogos, as páginas Play, Achievements e Bug Report, os links e pastas de About por chamadas simuladas, os tamanhos em 100%, 150% e 225%, o ajuste da janela do jogo, as traduções em português, a persistência num diretório temporário, a identificação da placa de vídeo (inclusive placas idênticas e a consulta real dos adaptadores), os limites de Render resolution e a conversão de configurações em 8x, o FPS com tempo sintético, o título, o contador e a tecla F2, e o Skip intro sobre as funções recompiladas reais do player de vídeo do jogo. Exige o checkout do TRG e as fontes geradas. `-Group Launcher -TrgDir <checkout>` aplica a série de patches do TRG numa cópia temporária. `-Group BringUp -SdkDir <sdk> -TrgDir <checkout>` verifica a limpeza de diretórios temporários, o fluxo de desenvolvimento sem argumento de mídia, o host e o launcher. `-Group Codegen` valida `config/overrides.toml` e `config/discovered-functions.toml` e confere as funções descobertas contra as fontes geradas. O grupo `Worker` exige Node.js com `node:sqlite`.

## Bug Report

O launcher mantém preview, sanitização dos logs e histórico local. `IM2_BUG_REPORT_URL` vem vazio. O Worker dedicado e o painel administrativo ficam em `server/iron-man-2-bug-reports`. O serviço usa o WebSocket `/reports`. O painel exige `ADMIN_TOKEN` e os recibos de jogador usam prefixo `IM2-`.

## Atualização

O updater aponta para `saulob/iron-man-2-recompiled`. Os nomes reservados para versões futuras são `IronMan2Recompiled-v<versão>-windows-x64.zip` e `IronMan2Recompiled-v<versão>-x86_64.AppImage`, acompanhados do SHA-256.

## Créditos e licenças

Os créditos dos ícones estão em [assets/launcher/icons/SOURCES.md](assets/launcher/icons/SOURCES.md). As licenças do SDK e dos componentes reutilizados ficam em [packaging/licenses](packaging/licenses). A evidência da mídia e os componentes portados estão no [relatório do bring-up](docs/bring-up.md).

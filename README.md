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

Os grupos `Installer`, `Icons`, `OfflineSave`, `RuntimeMemory`, `GpuStability`, `AudioXma`, `CrashDiagnostics`, `CpuRuntime` e `GpuPerformance` usam por padrão `out\build\win-amd64-tests`, separado do build do jogo, e `-BuildDir` o substitui. O script carrega o Visual Studio com Clang, configura o diretório quando necessário e compila de forma incremental os testes do grupo antes de executá-los. Os grupos que usam o runtime também conferem o runtime instalado e copiam suas DLLs para junto dos testes.

`-Group Media -Iso <arquivo>` confere a identidade da mídia em modo somente leitura. `-Group Runtime` confere a ordem dos patches do SDK e o runtime instalado. `-Group CpuRuntime` testa relógio guest, timer queue, esperas, locks de interrupção guest, MMIO, WAIT_REG_MEM, fences e vblank no runtime instalado, recompila fixtures PowerPC com o `rexglue` instalado e confere a série de patches e as fontes geradas. `-Group GpuPerformance` testa, sem abrir janela nem dispositivo gráfico, os auxiliares de GPU do plugin instalado (escrita de registradores em bloco, constantes inalteradas, páginas válidas da memória compartilhada, tiles sujos da EDRAM e bits de stencil, memos de draw e sampler, writeback adiado de resolves e fila limitada de submissões D3D12 com fences e perda de dispositivo), os valores padrão e as fontes das opções de GPU, a série de patches e ThinLTO/PGO, e imprime microbenchmarks informativos. `-Group Launcher -TrgDir <checkout>` aplica a série de patches do TRG numa cópia temporária. `-Group BringUp -SdkDir <sdk> -TrgDir <checkout>` verifica a limpeza de diretórios temporários, o fluxo de desenvolvimento sem argumento de mídia, o host e o launcher. `-Group Codegen` valida `config/overrides.toml` e `config/discovered-functions.toml` e confere as funções descobertas contra as fontes geradas. O grupo `Worker` exige Node.js com `node:sqlite`.

## Bug Report

O launcher mantém preview, sanitização dos logs e histórico local. `IM2_BUG_REPORT_URL` vem vazio. O Worker dedicado e o painel administrativo ficam em `server/iron-man-2-bug-reports`. O serviço usa o WebSocket `/reports`. O painel exige `ADMIN_TOKEN` e os recibos de jogador usam prefixo `IM2-`.

## Atualização

O updater aponta para `saulob/iron-man-2-recompiled`. Os nomes reservados para versões futuras são `IronMan2Recompiled-v<versão>-windows-x64.zip` e `IronMan2Recompiled-v<versão>-x86_64.AppImage`, acompanhados do SHA-256.

## Créditos e licenças

Os créditos dos ícones estão em [assets/launcher/icons/SOURCES.md](assets/launcher/icons/SOURCES.md). As licenças do SDK e dos componentes reutilizados ficam em [packaging/licenses](packaging/licenses). A evidência da mídia e os componentes portados estão no [relatório do bring-up](docs/bring-up.md).

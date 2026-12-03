# Relatório do bring-up

## Mídia original

| Campo | Evidência local |
| --- | --- |
| ISO | `Iron Man 2 (USA, Europe) (En,Fr,De,Es,It).iso` |
| Formato | XGD2 de 7.838.695.424 bytes, com XDVDFS na partição de jogo em `0x0FD90000` |
| SHA-256 da ISO | `5F305063480BBF610115700736E3B5C45EFEE5EA4404E4D449E2EBD8DADCC3C9` |
| Título XDBF | `Iron Man 2` |
| Execution ID | Title ID `53450836`, Media ID `2DF670B9`, disco 1 de 1 |
| Versão e versão-base | `0.0.0.1` para ambas |
| Região | Livre, máscara do XEX `0xFFFFFFFF` |
| Executável | `Default.xex`, XEX2 PowerPC, 9.285.632 bytes |
| SHA-256 do XEX | `EA0353A957D3C7367544131605D3EEDF04FA1A2911A94465E93F3F688A6F9A3C` |
| Nome PE original | `RidersXenon-ReleaseDVD_Final.exe` |
| Image base e entry point | `0x82000000` e `0x82434F98` |
| Imagem carregada | `0xAD0000` bytes, SHA-256 `2977EC7E4ABF8654C09DEAE3D2D38659CF705E8262A183D604CCC995677F1C85` |
| TLS | 64 slots, dados iniciais em `0x82A79600`, tamanhos `0x14` e `0x14` |
| Seções PE executáveis | `.text` em RVA `0x1A0000`, tamanho virtual `0x69F5C4`. `PSFD00` em RVA `0x83F600`, tamanho virtual `0x50F4` |
| Outras seções PE | `.rdata`, `.pdata`, `.data`, `.tls`, `.XBMOVIE`, `.idata`, `.XBLD` e `.reloc` |
| XDBF | Recurso `53450836` em `0x82A79880`, 68 entradas, 50 conquistas com 50 ícones correspondentes e 1.000 Gamerscore |

O XDVDFS contém 77 arquivos. Na raiz estão um XEX, 52 pacotes `.pkg`, 21 vídeos `.usm` e `nxeart`. `$SystemUpdate` tem dois arquivos de sistema. A instalação usa os 75 arquivos da raiz, totalizando 6.388.297.312 bytes. A análise de disco encontrou um único módulo XEX. A busca pública pelo Title ID e Media ID ficou sem um Title Update ou patch Canary confirmado para essa mídia. [Registro Xenia](https://github.com/xenia-project/game-compatibility/issues/995) · [Xenia Canary Game Patches](https://github.com/xenia-canary/game-patches)

O binário traz os identificadores internos `RidersGame` e `GhRiders`, Havok `6.6.0-r1`, FMOD, FaceFX, CRI Movie `2.04`, CRI ADX `1.00.07`, zlib e libpng. A linhagem pública do motor e as versões de FMOD e FaceFX ficaram indeterminadas. As bibliotecas estáticas incluem `XAPILIB`, `XAUDIO2`, `XAPOBA`, `D3DX9` e `D3D9LTCG` da família XDK `2.0.9328`.

Os vídeos usam o contêiner CRID. O vídeo de créditos traz MPEG-1 a 1280×720 e 30 fps com áudio ADX de 48 kHz e seis canais. Três pacotes de áudio têm bancos FSB4. O codec dos bancos e a resolução 3D do jogo continuam indeterminados. O binário importa funções XMA, XAudio e de consulta ao modo de vídeo.

As tabelas do SDK local cobrem os 199 ordinais distintos importados, 141 de `xboxkrnl.exe` e 58 de `xam.xex`. A imagem contém 128 thunks de kernel e 58 de XAM. Seis imports usam `REX_EXPORT_STUB` no SDK de base. Esse macro registra o símbolo, emite um aviso se for chamado e deixa o contexto PPC intacto, inclusive `r3`.

| Biblioteca | Ordinal | Import | Comportamento na série de patches do projeto |
| --- | --- | --- | --- |
| `xboxkrnl.exe` | `0x10F` | `ObReferenceObject` | O patch `0059` agora usa a implementação do Crackdown. Verifica o endereço legível e a assinatura do objeto guest, resolve o objeto com o lock de kernel e retém o handle. |
| `xboxkrnl.exe` | `0x2B1` | `MicDeviceRequest` | Emite aviso e preserva o contexto. |
| `xboxkrnl.exe` | `0x2E1` | `RmcDeviceRequest` | Emite aviso e preserva o contexto. |
| `xam.xex` | `0x010` | `NetDll_WSAGetOverlappedResult` | Emite aviso e preserva o contexto. |
| `xam.xex` | `0x041` | `NetDll_XNetConnect` | Emite aviso e preserva o contexto. |
| `xam.xex` | `0x042` | `NetDll_XNetGetConnectStatus` | Emite aviso e preserva o contexto. |

A presença no import table comprova a dependência estática. O momento da primeira chamada dos seis imports exige um trace. O host mostra o launcher em `OnFinalizePaths` e só configura `callbacks.play` quando o guest compilado confere com o fingerprint do runtime e com o ponto de entrada. Sem isso Play fica bloqueado e `ConstructRuntime` retorna `false`. O codegen gerou as fontes do guest sem erros de validação (26.400 funções registradas). O jogo ainda não foi compilado nem iniciado.

O relatório do Xenia registrou fontes de menu e geometria 3D ausentes no build `f89b462`. A issue relacionada localizou a regressão das fontes entre `1.0.1367` e `1.0.1368`, na separação de `texture_config` do cache Vulkan. Um relato posterior registrou o jogo em execução com pixelização ao escalar a resolução, sem identificar o build usado. A correção para esse título e sua equivalência no ReXGlue continuam sem confirmação. [Xenia #995](https://github.com/xenia-project/game-compatibility/issues/995) · [Xenia #1197](https://github.com/xenia-project/xenia/issues/1197) · [Relato posterior](https://github.com/xenia-project/game-compatibility/issues/995#issuecomment-1506196959)

## Reuso e adaptação

- **Instalador**. O leitor XDVDFS e SHA-256 vêm do Crackdown `81244cd`, com ajuste de namespace. `src/game_files.cpp` e `src/content_fs.cpp` mantêm o fluxo existente de staging, verificação, troca com backup e recuperação. A adaptação verifica os IDs do XEX e o SHA-256 antes da cópia, usa o manifesto da mídia real, bloqueia instalações concorrentes no mesmo diretório e recusa substituir uma árvore com arquivos estranhos.
- **Launcher**. Base TMNT `337eefc`, TRG `b384a28c712c9320eea8f9d50639dec49981b6c1` com os 15 patches do Crackdown `8d88a21`: os doze do TMNT mais sidebar rolável, Sponsor antes da nota do rodapé e escala dinâmica de renderização. A aba Play recebeu do Crackdown o arrastar e soltar de ISO ou pasta, e mostra a versão suportada. Layout, navegação, DPI, tela cheia, settings, controles, oito abas, status, Save, cancelamento, Sponsor, About e controles de atualização e Bug Report foram portados. Os ícones genéricos e sponsor heart vieram do TMNT. A arte abstrata em vermelho e dourado foi criada para este launcher. A resolução e os filtros em jogo ainda precisam de validação. O host usa as mesmas entradas de launcher e separa o local dos dados do jogo e dos dados do usuário.
- **ReXGlue**. Pin `v0.10.0 / f5337cdc947ff6d4c4196737e2c807a48f2a1fc2`, compartilhado pelas referências locais de TMNT, Crackdown, Hard Corps, Geometry Wars, Marvel, Golden Axe e SSF2T. Assim o launcher, as ferramentas e as variantes de runtime partem da mesma ABI. A ordem está em `patches/rexglue-sdk/patches.txt`. São 95 patches, 84 selecionados no Windows e 73 no Linux. Dos 78 oriundos do TMNT, 71 mantêm os bytes e sete receberam ajustes de identidade. Os oito do Crackdown mantêm os bytes. O `0059` incorpora o `0112-kernel-object-leaks-and-ob-ref.patch` do Crackdown e substitui a versão anterior, que já tratava vazamentos de objetos. As duas séries completas aplicaram ao SDK pinado em cópias temporárias. Os nove últimos (`0133` a `0141`) corrigem warnings do compilador do SDK. Quem os adiciona invalida o stamp do runtime instalado, e o próximo `build.ps1` o recompila.
- **Overrides e funções descobertas**. Cinco alvos de desvio sem função (`0x82499074`, `0x824B3550`, `0x824B3668`, `0x825690B0` e `0x8276FBC0`) interrompiam a fase Validate. Três eram caudas compartilhadas de `return 0` dentro de funções folha sem `.pdata`, um era o thunk que ajusta `this` em +8 e um era o stub que grava o vtable e salta para outra função. Os cinco blocos entram em `config/overrides.toml` com `end`, como no TMNT e no Geometry Wars. `tools/find-missing-functions.py` vem do TMNT, com tamanho e base desta imagem. Ele leu 12.806 alvos de dados e aplicou os 62 de confiança HIGH em `config/discovered-functions.toml`. `tools/check-function-config.py` valida os dois arquivos e o grupo `Codegen` do `test.ps1` o executa.
- **Primeiro boot: função ausente na PSFD00**. Três threads do decodificador abortaram em `Call to invalid or unregistered function at guest address 0x82840768` (`0xC0000409` com parâmetro 7 é o `abort()` do `REX_FATAL`). `0x82840768` é uma função folha da seção executável `PSFD00` (`0x8283F600`-`0x828446F4`), que só é alcançada pelos ponteiros que `0x8274A1FC` monta com lis/addi numa tabela de callbacks. O scanner tratava como código apenas o `.text` antes dos thunks de import, então nunca a viu. Agora ele cobre todas as seções executáveis, como no Golden Axe. Também foram portados de lá o conjunto noreturn, caudas compartilhadas, absorção de fragmentos, tabelas de switch dentro do código (`JUMPTABLE`), `--callbacks`, `--orphans` e `--self-check`. Duas regras novas: um alvo que só recebe desvios de dentro do próprio corpo não encerra a função, e uma palavra de dados isolada que aponta para depois de uma instrução que não termina bloco não divide um corpo. Com isso entram `0x82840768`, `0x82371568` (setter de vtable) e `0x824639A8` (folha VMX devolvida por ponteiro). Resultado: 65 HIGH, 0 MEDIUM, 120 LOW, 101 EH, 406 JUMPTABLE e 26.403 funções registradas, sem nenhum corpo existente alterado. No Windows, o `SIGABRT` do `REX_FATAL` agora grava o bloco CRASH REPORT com o alvo indireto e as funções registradas vizinhas.
- **Conquistas e diagnósticos**. A aba Achievements usa o modo de ferramentas do SDK para ler o XDBF do XEX instalado. A base de log, política de retenção, captura de falhas e `user_data` vem do TMNT, com minidump do Crackdown para Windows. O primeiro log do host inclui identidade da mídia, fingerprint do runtime, sistema e adaptador. Conquistas em sessão, persistência de save e falhas de guest ainda precisam de boot.
- **Updater e Bug Report**. O cliente e helper do updater vêm do TMNT. O Bug Report porta preview, sanitização, histórico, recibos privados e mensagens de status. O Worker e painel reutilizam o armazenamento e o histórico do TMNT, com identidade e namespace próprios, rotas restritas a relatórios e envio desabilitado por padrão. O modo de testes usa SQLite em memória.
- **Linux**. Presets e RPATH do SDK, AppRun, arquivo desktop, runtime AppImage pinado com fallback FUSE e verificador de glibc 2.31 foram preparados. O build e a montagem final do AppImage continuam pendentes.

Documentos consultados localmente incluem `Hard Corps/docs/rexglue-reference/19-cross-project-porting-guide.md`, `TMNT/docs/cross-project-parity-audit.md` e `TMNT/docs/bug-reports.md`. As referências externas foram usadas para conferir os padrões de SDK, launcher e instalação de disco. [ReXGlue v0.10.0](https://github.com/rexglue/rexglue-sdk/releases/tag/v0.10.0) · [The Simpsons Game](https://github.com/YesterMester/TheSimpsonsGameRecomp) · [King Kong](https://github.com/TekRantGaming/king-kong-recompiled) · [Earthworm Jim HD](https://github.com/TekRantGaming/earthworm-jim-hd-recompiled)

## Validação executada

- 156 verificações C++ passaram em diretório temporário com GCC e warnings tratados como erros. Incluem XDVDFS, versão, mídia, instalação por ISO e pasta sintéticas, staging, cancelamento, bloqueio concorrente, rollback e saves em pasta separada. A validação somente leitura aceitou a ISO real. A instalação completa da ISO real ficou para o teste manual.
- O fluxo de desenvolvimento não recebe a mídia por argumento. A entrada de codegen vem de `tools/local/dev-media.txt` ou de `IM2_DEV_ISO`, e o `default.xex` extraído em `game/xex` conferiu o SHA-256 do manifesto. Esse arquivo local e a pasta `game` não são versionados.
- O utilitário XEX portado reproduziu a impressão digital da imagem analisada. Os testes headless do Worker passaram três cenários. Não houve conexão ao Worker, deploy ou envio de relatório.
- O Clang de Windows compilou a biblioteca do launcher e a unidade de tradução do host e vinculou `trg-updater` sem warnings de compilador. O alvo de verificação recusou o SDK ausente. Sete cenários sintéticos confirmaram a checagem de fingerprints e artefatos do runtime.
- O PowerShell 5.1 rodou os grupos do runner. Os scripts Bash passaram a checagem de sintaxe e o comparador de versões glibc passou o autoteste. Execução em PowerShell 7, Linux, renderização, DPI, controles e captura de minidump ainda precisam de validação.
- Na revisão do patch de kernel, o grupo `Media` reconfirmou o hash do XEX, a série Windows aplicou 75 patches e a Linux aplicou 69. As cinco unidades C++ afetadas pelo patch passaram em `clang++ -fsyntax-only -fno-char8_t -Werror` no Windows, com a opção `-fno-char8_t` do SDK. O grupo `Runtime` verificou o inventário e registrou os binários como pendentes porque o SDK do projeto ainda está ausente.

Os fluxos do jogador e do mantenedor estão no [README](../README.md). O build completo do jogo e o primeiro boot ainda não foram executados. As mudanças ficam no worktree da branch `feature/initial-bringup`.

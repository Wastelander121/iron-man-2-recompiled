# Bug Report

Este documento descreve o Bug Report do launcher, o acompanhamento dos relatórios (My reports), a confirmação de correção, o envio opcional do relatório de falha, o Worker e o painel privado. Não há endereço do serviço publicado: `IM2_BUG_REPORT_URL` vem vazio, e sem ele o launcher informa que o serviço não está disponível. Nenhum endereço de outro jogo é usado como reserva.

## Launcher

- A página pede a descrição (10 a 500 caracteres), oferece até 5 logs do jogo, mostra o que seria enviado e só envia quando o jogador pressiona Send report. Nada é enviado sozinho, e o envio nunca inicia o jogo.
- A leitura dos logs, o filtro de privacidade, a montagem da prévia e o envio rodam fora da thread da interface e podem ser cancelados. Fechar o launcher cancela e aguarda essas tarefas.
- Mudar a descrição, o log, a caixa do relatório de falha ou os dados do jogo invalida a prévia. A prévia mostra exatamente os campos que vão no pedido, incluindo o indicador de log encurtado.
- Dados enviados: descrição, versão do launcher, imagem do jogo, Title ID, Media ID, build do jogo, SHA-256 do XEX (somente com o jogo identificado), plataforma, sistema operacional, versão do runtime, nome do log, indicador de log encurtado e o texto do log filtrado (até 64 KiB, o final do arquivo). Campos desconhecidos ficam vazios; nada é inventado.
- O relatório técnico de build desconhecido (`im2-build-diagnostics/1`, prefixo `Build diagnostics:`, até 400 linhas e 32 KiB) faz parte do log e pode ser enviado com Detailed logging desligado, sem instalação válida e sem iniciar o jogo.
- O filtro remove nomes de usuário e de máquina, pastas pessoais, de perfil e de instalação, caminhos Windows, Linux e UNC (inclusive Unicode), endereços locais, tokens, cabeçalhos Authorization, cookies, recibos e segredos. Ficam IDs, SHA-256, endereços guest, módulos, offsets, imports, locators, o relatório de build e a pilha de falha.
- Um envio que falha mantém o formulário, a prévia, o consentimento e a identidade do relatório. Enviar de novo usa a mesma chave de repetição (`request_id`) e não cria outro relatório. O envio em andamento fica gravado de forma atômica em `bug_report_pending.json` (pasta de dados do usuário, somente o dono lê), antes da primeira conexão: chave `request_id`, campos aprovados com o log já filtrado, capabilities da prévia, identidade do relatório de falha (caminho, nome, tamanho e SHA-256, sem uma segunda cópia do arquivo) e, depois que o serviço aceita, o Report ID e o recibo privado.
- Fechar o launcher no meio de um envio, ou perder a resposta, não cria um relatório novo: ao abrir de novo, a página mostra "An earlier report was not finished" com **Resume sending** e **Discard**. Nada é reenviado sem o clique do jogador. Retomar usa a mesma chave e os mesmos campos; o serviço devolve o mesmo relatório (`replayed`).
- Editar o formulário depois de uma tentativa é um relatório novo, com chave nova: o relatório interrompido continua disponível para retomar até ser enviado, descartado ou substituído por um novo envio. O estado pendente sai quando o relatório fica completo, quando o serviço o recusa ou quando o anexo não pode mais ser retomado; um arquivo danificado ou inverossímil é separado (`.damaged`) e nada é retomado dele.
- Se o relatório já foi aceito e só o relatório de falha ficou incompleto, o relatório entra em My reports ao abrir o launcher e a página oferece **Send crash report again**.
- O transporte é o WebSocket do launcher (`src/online/websocket.h`), não o transporte HTTP do updater.

## My reports

O histórico local (`bug_reports.json`, gravado de forma atômica) guarda o Report ID, a data, o status, a build do jogo, a versão enviada, a última mensagem do desenvolvedor, o estado da confirmação e o recibo privado. A tela atualiza ao entrar e por Refresh, mantém os dados válidos durante a atualização e não repete pedidos. "What was sent" mostra o instantâneo que o serviço guardou. "Remove from this PC" só remove o registro local; sem o recibo, o relatório não pode mais ser consultado daqui, e a tela avisa.

Mensagem do desenvolvedor: "Message from developer" e "New reply" aparecem na aba e na lista. Uma mudança de status não é uma mensagem nova, atualizar não é ler, só abrir a mensagem a marca como vista, e uma mensagem editada volta a não vista.

Estados (valores de rede preservados): New, Investigating, Awaiting player test (`awaiting_player_test`), Fixed, Cannot reproduce, Duplicate, Closed. Só Fixed leva `fixed_version`. O status do administrador e a resposta do jogador são independentes.

## Confirmação de correção

Com o status Awaiting player test, a tela pergunta "Did this fix the issue?" com "Yes, fixed" e "No, still happening". O Worker guarda o Report ID, a revisão do pedido, a versão do port, a build do jogo, a hora do servidor e pending, fixed ou not_fixed. A primeira resposta é definitiva; repetir a mesma é uma nova tentativa, e outra resposta recebe `already_answered`. Um pedido antigo recebe `stale_request`, e um recibo errado, `not_found`. "Yes" não muda o status nem a versão corrigida. "No" oferece "Send a new report" e não envia nada sozinho. O administrador pode pedir um novo teste, o que cria uma nova revisão.

## Relatório de falha (opcional)

- Desligado por padrão: "Attach crash report". O dump é o da sessão exata do log escolhido (`iron_man_2_NNN.dmp` ou `_2` a `_16`), nunca "o mais recente". Precisa ser arquivo comum, sem link, de 32 bytes a 8 MiB, com assinatura e diretório de streams de um minidump e o comentário da sessão correto.
- A prévia mostra só o nome, o tamanho e o aviso de que o relatório não passa pelo filtro de privacidade. O arquivo é verificado de novo antes do envio e antes de retomar. Se mudou depois da prévia ou depois de o relatório existir, não é enviado: o SHA-256 anunciado o identifica, o protocolo não permite trocar um anexo incompleto, o relatório de texto é mantido e nenhum relatório novo é criado. A página informa o motivo.
- Envio em blocos de 64 KiB com offset conferido, progresso real, até 3 tentativas retomando do que o serviço guarda, e conferência final de tamanho e SHA-256. Cancelar mantém o relatório; enviar de novo continua de onde parou e nunca cria um segundo relatório. Um dump incompleto não pode ser baixado.

## Worker e painel

Código em `server/iron-man-2-bug-reports`: Durable Object SQLite `IronMan2Reports` (binding `REPORTS`), WebSocket `/reports`, painel e API em rotas administrativas. As mudanças de esquema são aditivas, sem reset do Durable Object, e funcionam nos dois sentidos com launchers antigos e novos.

Compatibilidade: a resposta de `hello` traz `capabilities` (`report_schema`, `incident_feedback`, `incident_dump`, `incident_idempotent`, tamanhos). O launcher só envia o que o serviço anunciou. Contra um serviço antigo, os campos novos (Title ID, Media ID, build, SHA-256 do XEX), `request_id` e o dump são omitidos do pedido **e da prévia**: ao abrir a prévia, o launcher pergunta ao serviço o que ele aceita (`hello`, sem enviar relatório) e a prévia mostra somente o que seria enviado; com um relatório de falha marcado e um serviço sem suporte, a prévia diz que ele não será enviado. Se o serviço mudar entre a prévia e o envio, nada é enviado e a página pede uma nova prévia. Se o serviço não puder ser consultado ao abrir a prévia, ela mostra tudo o que este launcher sabe enviar e o envio confere de novo. Os dados técnicos continuam no log, e "What was sent" mostra o que o serviço guardou.

Painel privado: autenticação por `Authorization: Bearer` em toda rota (sem token no endereço, sem cookie, sem CSRF), lista paginada (100 por página) com contador de New pelo status real, filtros de status e de resposta do jogador, log, metadados do jogo, relatório de build desconhecido, download autenticado do dump (`no-store`, `Content-Disposition` seguro), mensagem ao jogador, status, versão corrigida, novo teste e exclusão com confirmação (remove relatório, log, dump e blocos juntos). O texto é sempre inserido como `textContent`, e a política CSP usa hashes. Sem `ADMIN_TOKEN` configurado, o painel e a API respondem 404.

Recibo: 64 hex gerados por CSPRNG; o Worker guarda só `sha256(salt|recibo|recibo)`. O recibo nunca vai a logs, prévia, relatório de falha, "What was sent", endereços, mensagens administrativas ou painel. O Report ID sozinho não basta; tentativas inválidas têm limite e as respostas não revelam se o ID existe. A chave de repetição `request_id` permite derivar o mesmo recibo quando a resposta se perdeu, sem guardá-lo; o mesmo `request_id` com conteúdo diferente recebe `request_conflict`.

### Valores efetivos de retenção e limites

| Dado | Valor |
| --- | --- |
| Relatórios com log | os 500 mais recentes |
| Status e recibo (sem log) | os 5000 mais recentes |
| Dumps completos | os 100 mais recentes |
| Upload de dump incompleto e seus blocos | 24 h |
| Chave de repetição (`request_id`) | 24 h |
| Contadores de limite por dia | 1 dia |
| Dump | no máximo 8 MiB, blocos de 64 KiB |
| Log | no máximo 64 KiB |

A varredura roda no alarme do Durable Object e é testada com relógio sintético.

Limites por operação (rajada, reposição): hello 12 e 1/15 s; envio por endereço 16 e 1/30 s, e no total 40 e 1/3 s; status 20 e 1/15 s; leitura 10 e 1/30 s; confirmação 10 e 1/30 s; dump 12 e 1/20 s; consultas no total 200 e 2/s; recibos inválidos 60 e 0,2/s. Por conexão: relatórios 10 e 0,3/s, mensagens 60 e 20/s, blocos de dump 160 e 40/s. Administração: 10 falhas de autenticação e 1 por minuto; 120 operações e 2/s. Ainda valem os limites por conta e por dia de `INCIDENT` (2 por hora, 10 por dia por conta, 30 por endereço, 300 no total).

## Transporte

- O Bug Report usa o WebSocket do launcher (`src/online/websocket.h`); a verificação do updater não se aplica. O endereço compilado só aceita `wss://host[:porta]/reports` ou `ws://localhost|127.0.0.1:porta/reports` (CMake), e o launcher recusa em tempo de execução qualquer `ws://` fora de localhost e qualquer endereço com usuário, senha, consulta ou fragmento. Não há endereço reserva nem rebaixamento de `wss` para `ws`.
- Windows: WinHTTP com a loja de certificados do sistema, sem opção de ignorar erros de certificado ou de nome do host. Linux: OpenSSL com `SSL_VERIFY_PEER` e verificação do nome do host (conferido por leitura do código, não executado).
- Conexão em 8 s; cada chamada em 20 s (um vigia fecha o socket); mensagens recebidas até 4 MiB; blocos de dump de 64 KiB; até 3 tentativas de dump, cada uma em nova conexão; cancelar fecha o socket da tarefa. Recibos nunca vão a logs, prévia, endereço ou mensagens de erro.

## Configuração e publicação manuais

Nada disto é executado pelos testes nem por `tools/worker.ps1`, que não publica, não cria nem altera recursos e não define segredos. Os valores entre colchetes angulares são escolhidos por quem publica; nenhum segredo fica no repositório.

```powershell
cd server\iron-man-2-bug-reports
npx wrangler login
npx wrangler secret put ADMIN_TOKEN
npx wrangler deploy
```

Depois de publicar, configure o launcher com o endereço `wss://<endereço do Worker>/reports` em `-DIM2_BUG_REPORT_URL`. O CMake aceita somente `wss://.../reports` ou `ws://localhost|127.0.0.1:<porta>/reports`.

`tools/worker.ps1 -Mode Check` valida `wrangler.toml` e o ponto de entrada sem executar nada. `-Mode DryRun` usa o wrangler local, o global ou `npx --no-install` (nunca baixa dependências) para `deploy --dry-run`, que só empacota; credenciais da Cloudflare são removidas do ambiente do processo. Sem wrangler, o DryRun falha e informa isso; a validação de arquivos não é apresentada como execução do Worker. `tools/test.ps1` roda o DryRun real quando há um wrangler instalado (no Worker ou global) e, sem ele, informa que não rodou, mantendo os testes com wrangler substituto.

## Testes

O estado pendente, a prévia por capabilities, o reinício após resposta perdida, o dump alterado e a política de endereço têm testes em `tests/bug_report_feedback_tests.cpp`. O serviço local de teste aceita `legacy=1` (responde como um serviço sem esquema 2) e `advance_ms` (adianta o relógio do serviço de teste para repor limites).

`.\tools\test.ps1 -Group BugReportFeedback` compila o alvo `iron_man_2_bug_report_feedback_group`, inicia o serviço local de teste (`server/iron-man-2-bug-reports/local/server.js`: o `ReportHub` real sobre SQLite em memória, somente em 127.0.0.1, porta livre, vida finita, encerrado ao final), executa os testes C++ com `IM2_TEST_REPORT_SERVICE` apontando para ele, a suíte Node completa do Worker e os testes de `tools/worker.ps1` com um wrangler substituto. Nada usa a rede, logs, dumps, recibos ou tokens reais.

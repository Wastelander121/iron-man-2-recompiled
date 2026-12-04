#pragma once

namespace iron_man_2 {

// Diagnostics temporários para o caminho de desbloqueio de achievements via XGI.
// Instala um hook em sub_8242FD28 (wrapper de XGIUserWriteAchievements) para
// registrar o ID do achievement solicitado e o resultado da chamada XMsg.
// A ser removido após confirmação do funcionamento em runtime.
void InstallAchievementDiagnostics();

}  // namespace iron_man_2

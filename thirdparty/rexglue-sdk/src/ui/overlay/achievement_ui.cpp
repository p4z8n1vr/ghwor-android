/**
 * @file        ui/overlay/achievement_ui.cpp
 * @brief       Texts of the achievement toast and list (see achievement_ui.h)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "ui/overlay/achievement_ui.h"

namespace rex::ui {

const AchievementTexts& AchievementTextsFor(u32 language) {
  static const AchievementTexts kEnglish = {"ACHIEVEMENT UNLOCKED",
                                            "Achievements",
                                            "Unlocked",
                                            "Locked",
                                            "Secret achievement",
                                            "Keep playing to discover it.",
                                            "{} to close",
                                            "No game is running."};
  static const AchievementTexts kJapanese = {"実績解除",         "実績",
                                             "解除済み",         "未解除",
                                             "シークレット実績", "プレイを続けて見つけよう。",
                                             "{}で閉じる",       "ゲームが実行されていません。"};
  static const AchievementTexts kGerman = {
      "ERFOLG FREIGESCHALTET", "Erfolge",
      "Freigeschaltet",        "Gesperrt",
      "Geheimer Erfolg",       "Spiel weiter, um ihn zu entdecken.",
      "{} zum Schließen",      "Es läuft kein Spiel."};
  static const AchievementTexts kFrench = {
      "SUCCÈS DÉBLOQUÉ", "Succès",
      "Débloqué",        "Verrouillé",
      "Succès secret",   "Continuez à jouer pour le découvrir.",
      "{} pour fermer",  "Aucun jeu n'est en cours."};
  static const AchievementTexts kSpanish = {"LOGRO DESBLOQUEADO", "Logros",
                                            "Desbloqueado",       "Bloqueado",
                                            "Logro secreto",      "Sigue jugando para descubrirlo.",
                                            "{} para cerrar",     "No hay ningún juego en marcha."};
  static const AchievementTexts kItalian = {
      "OBIETTIVO SBLOCCATO", "Obiettivi",
      "Sbloccato",           "Bloccato",
      "Obiettivo segreto",   "Continua a giocare per scoprirlo.",
      "{} per chiudere",     "Nessun gioco in esecuzione."};
  static const AchievementTexts kPortuguese = {
      "CONQUISTA DESBLOQUEADA", "Conquistas",
      "Desbloqueada",           "Bloqueada",
      "Conquista secreta",      "Continue jogando para descobri-la.",
      "{} para fechar",         "Nenhum jogo em execução."};
  switch (language) {
    case 2:
      return kJapanese;
    case 3:
      return kGerman;
    case 4:
      return kFrench;
    case 5:
      return kSpanish;
    case 6:
      return kItalian;
    case 9:
      return kPortuguese;
    default:
      return kEnglish;
  }
}

}  // namespace rex::ui

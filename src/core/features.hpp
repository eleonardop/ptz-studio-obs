// PTZ Studio OBS - teste de recursos da câmera: rastreamento por IA e velocidade de ida ao preset.
// Copyright (C) 2026 eleonardop - GPL-2.0-or-later
//
// Cada fabricante usa um formato diferente e a documentação da LJ510 não diz qual ela aceita.
// O teste tenta os formatos conhecidos e só aceita um quando há prova:
//   1. a câmera responde "comando desconhecido" -> formato descartado;
//   2. rastreamento: liga e pergunta o estado à câmera (81 09 7E 11 54 FF);
//   3. velocidade do preset: mede o tempo da viagem até o preset com o grau mais rápido e com um lento;
//   4. sem prova automática, pergunta ao operador (Sim/Não), se houver quem responda.
// Uma câmera que responde "aceito" até para um comando sem sentido não serve de prova (passo 1 vira pergunta).
#pragma once
#include "net.hpp"
#include "settings.hpp"

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace ptz {

struct FeatureProbeOptions {
	bool testTracking = true;
	int presetSlot = -1; // preset usado para medir a velocidade (precisa estar longe do Home); -1 = não testar
	int presetGradeAfter = 12; // velocidade (1..24) deixada na câmera no fim
	// Pergunta Sim/Não ao operador (bloqueia até a resposta). Nulo = sem perguntas (só provas automáticas).
	// "abort" deve ser consultado enquanto espera (a cada 200 ms ou menos): verdadeiro = o teste foi parado ou a
	// câmera entrou no ar; a pergunta sai da tela e devolve Não (o teste desliga a IA e para na hora).
	std::function<bool(const std::string &question, const std::function<bool()> &abort)> ask;
	std::function<void(const std::string &)> progress;
	const std::atomic<bool> *cancel = nullptr;
	// Consultado antes de cada movimento: falso = parar já (a câmera entrou no ar). Nulo = sempre pode.
	std::function<bool()> mayMove;
	// tempos (os testes automáticos usam menores)
	int settleMs = 500;     // posição igual por este tempo = câmera parada
	int maxTravelMs = 20000; // viagem mais longa que isto: conta como "bem lenta" e o teste segue
};

struct FeatureReport {
	bool reachable = false;
	bool acksEverything = false; // respondeu "aceito" a um comando sem sentido
	bool positionInquiry = false;
	TrackCmd track = TrackCmd::Nenhum;
	bool trackStatus = false;  // informa se o rastreamento está ligado
	std::string trackProof;    // como foi confirmado
	PresetSpeedCmd presetSpeed = PresetSpeedCmd::Nenhum;
	std::string presetProof;
	bool presetTested = false;
	bool cancelled = false;
	bool stoppedOnAir = false; // interrompido porque a câmera entrou no ar
	bool trackLeftOn = false;  // a câmera ligou o rastreamento e não desligou pelo comando
	bool busy = false;         // a câmera respondeu "ocupada" (erro 03): o resultado não vale, testar de novo
	std::vector<std::string> lines; // resumo em português para a tela
};

FeatureReport probeFeatures(const Camera &cam, const FeatureProbeOptions &opt);

} // namespace ptz

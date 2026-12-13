#pragma once
#include <drogon/drogon.h>
#include <json/json.h>
#include <string>

/**
 * Paiement
 * Simulateur de paiement d'abonnement (Orange Money / MTN Mobile Money).
 * Le jour où un vrai opérateur est branché, c'est cette fonction qu'on remplace :
 * le reste (vérification, activation, audit) ne change pas.
 */
namespace Paiement
{
    // Le simulateur n'est actif que si config.json contient "simulation_paiement": true
    inline bool simulationActive()
    {
        return drogon::app().getCustomConfig().get("simulation_paiement", false).asBool();
    }

    inline bool modeValide(const std::string &mode)
    {
        return mode == "ORANGE_MONEY" || mode == "MTN_MOMO";
    }

    // SUCCES, ECHEC, ANNULE, ou MONTANT_INCORRECT (pour tester le contrôle côté serveur)
    inline bool scenarioValide(const std::string &scenario)
    {
        return scenario == "SUCCES" || scenario == "ECHEC" || scenario == "ANNULE" || scenario == "MONTANT_INCORRECT";
    }

    // Réponse JSON du « prestataire » simulé
    inline Json::Value simuler(const std::string &reference,
                               double montant,
                               const std::string &devise,
                               const std::string &mode,
                               const std::string &scenario)
    {
        Json::Value rep;
        rep["fournisseur"] = "SIMULATEUR";
        rep["mode_paiement"] = mode;
        rep["reference"] = reference;
        rep["transaction_id"] = "SIM-" + drogon::utils::getUuid();
        rep["montant"] = (scenario == "MONTANT_INCORRECT") ? montant - 1000.0 : montant;
        rep["devise"] = devise;
        rep["date"] = trantor::Date::now().toDbStringLocal();

        if (scenario == "ECHEC")
        {
            rep["statut"] = "ECHEC";
            rep["message"] = "Solde insuffisant (simulation).";
        }
        else if (scenario == "ANNULE")
        {
            rep["statut"] = "ANNULE";
            rep["message"] = "Paiement annulé par l'utilisateur (simulation).";
        }
        else
        {
            rep["statut"] = "SUCCES";
            rep["message"] = "Paiement accepté (simulation).";
        }
        return rep;
    }
} // namespace Paiement
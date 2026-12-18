#include "AbonnementController.h"
#include "../utils/Outils.h"
#include "../utils/Paiement.h"
#include <cmath>
#include <sstream>

using namespace drogon;
using namespace Outils;

// ------------------------------------------------------------
// Utilitaires propres à ce fichier
// ------------------------------------------------------------

static const std::vector<std::string> ROLES_ADMIN = {"ADMIN_ENTREPRISE"};

// Texte de la colonne, ou null JSON si la valeur est NULL en base
static Json::Value texteOuNull(const orm::Row &ligne, const char *colonne)
{
    if (ligne[colonne].isNull())
        return Json::Value();
    return Json::Value(ligne[colonne].as<std::string>());
}

// Colonne JSON (liste de textes) lue comme tableau ; tableau vide si absente ou invalide
static Json::Value listeDepuisJson(const orm::Row &ligne, const char *colonne)
{
    Json::Value vide(Json::arrayValue);
    if (ligne[colonne].isNull())
        return vide;

    Json::CharReaderBuilder constructeur;
    std::string erreurs;
    std::istringstream flux(ligne[colonne].as<std::string>());
    Json::Value valeur;
    if (Json::parseFromStream(constructeur, flux, &valeur, &erreurs) && valeur.isArray())
        return valeur;
    return vide;
}

// Vérifie la réponse du prestataire par rapport à ce qui est enregistré en base.
// Retourne "" si tout est cohérent, sinon la raison du rejet.
static std::string verifier(const Json::Value &rep, const std::string &reference, double montant, const std::string &devise)
{
    if (!rep.isObject())
        return "réponse illisible";
    if (rep["reference"].asString() != reference)
        return "référence différente";
    if (!rep["montant"].isNumeric() || std::fabs(rep["montant"].asDouble() - montant) > 0.005)
        return "montant différent";
    if (rep["devise"].asString() != devise)
        return "devise différente";
    std::string statut = rep["statut"].asString();
    if (statut != "SUCCES" && statut != "ECHEC" && statut != "ANNULE")
        return "statut inconnu";
    return "";
}

static std::string lienAbonnement(uint64_t entrepriseId)
{
    return "/entreprise/" + std::to_string(entrepriseId) + "/abonnement";
}

// ------------------------------------------------------------
// GET /api/v1/entreprises/{id}/abonnement
// Abonnement actuel, paiement en attente, plans disponibles et historique des paiements
// ------------------------------------------------------------
void AbonnementController::etat(const HttpRequestPtr &req,
                                std::function<void(const HttpResponsePtr &)> &&callback,
                                uint64_t entrepriseId)
{
    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               {
        auto db = app().getDbClient();
        auto erreurBd = [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); };
        auto corps = std::make_shared<Json::Value>();
        (*corps)["simulation"] = Paiement::simulationActive();

        // 1) Abonnement actif et nombre de membres actifs
        db->execSqlAsync(
            "SELECT (SELECT COUNT(*) FROM MEMBRE_ENTREPRISE WHERE entreprise_id = ? AND statut = 'ACTIF') AS membres_actifs, "
            "       a.id, a.statut, a.date_debut, a.date_fin, a.montant, "
            "       DATEDIFF(a.date_fin, CURDATE()) AS jours_restants, "
            "       p.code, p.nom, p.prix, p.devise, p.max_utilisateurs "
            "FROM ABONNEMENT a JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id "
            "WHERE a.entreprise_id = ? AND a.statut = 'ACTIF' ORDER BY a.date_fin DESC LIMIT 1",
            [=](const orm::Result &r) {
                if (r.empty())
                {
                    (*corps)["abonnement"] = Json::Value();
                    (*corps)["membres_actifs"] = 0;
                }
                else
                {
                    const auto &l = r[0];
                    Json::Value a;
                    a["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                    a["statut"] = l["statut"].as<std::string>();
                    a["date_debut"] = l["date_debut"].as<std::string>();
                    a["date_fin"] = l["date_fin"].as<std::string>();
                    a["jours_restants"] = l["jours_restants"].as<int>();
                    a["montant"] = l["montant"].as<double>();
                    a["plan_code"] = l["code"].as<std::string>();
                    a["plan_nom"] = l["nom"].as<std::string>();
                    a["gratuit"] = l["prix"].as<double>() <= 0.0;
                    a["max_utilisateurs"] = l["max_utilisateurs"].isNull()
                                                ? Json::Value()
                                                : Json::Value(l["max_utilisateurs"].as<int>());
                    (*corps)["abonnement"] = a;
                    (*corps)["membres_actifs"] = (Json::Int64)l["membres_actifs"].as<int64_t>();
                }

                // 2) Abonnement en attente de paiement
                db->execSqlAsync(
                    "SELECT a.id, a.plan_id, a.montant, p.nom, p.devise "
                    "FROM ABONNEMENT a JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id "
                    "WHERE a.entreprise_id = ? AND a.statut = 'EN_ATTENTE' ORDER BY a.id DESC LIMIT 1",
                    [=](const orm::Result &re) {
                        if (re.empty())
                            (*corps)["en_attente"] = Json::Value();
                        else
                        {
                            Json::Value e;
                            e["id"] = (Json::UInt64)re[0]["id"].as<uint64_t>();
                            e["plan_id"] = (Json::UInt64)re[0]["plan_id"].as<uint64_t>();
                            e["plan_nom"] = re[0]["nom"].as<std::string>();
                            e["montant"] = re[0]["montant"].as<double>();
                            e["devise"] = re[0]["devise"].as<std::string>();
                            (*corps)["en_attente"] = e;
                        }

                        // 3) Plans disponibles
                        db->execSqlAsync(
                            "SELECT id, nom, code, description, prix, devise, duree_mois, max_utilisateurs, fonctionnalites "
                            "FROM PLAN_ABONNEMENT WHERE statut = 'ACTIF' ORDER BY prix, id",
                            [=](const orm::Result &rp) {
                                Json::Value plans(Json::arrayValue);
                                for (const auto &p : rp)
                                {
                                    Json::Value j;
                                    j["id"] = (Json::UInt64)p["id"].as<uint64_t>();
                                    j["nom"] = p["nom"].as<std::string>();
                                    j["code"] = p["code"].as<std::string>();
                                    j["description"] = texteOuNull(p, "description");
                                    j["prix"] = p["prix"].as<double>();
                                    j["devise"] = p["devise"].as<std::string>();
                                    j["duree_mois"] = p["duree_mois"].as<int>();
                                    j["max_utilisateurs"] = p["max_utilisateurs"].isNull()
                                                                ? Json::Value()
                                                                : Json::Value(p["max_utilisateurs"].as<int>());
                                    j["fonctionnalites"] = listeDepuisJson(p, "fonctionnalites");
                                    plans.append(j);
                                }
                                (*corps)["plans"] = plans;

                                // 4) Historique des paiements
                                db->execSqlAsync(
                                    "SELECT pa.id, pa.reference_transaction, pa.montant, pa.devise, pa.mode_paiement, "
                                    "       pa.statut, pa.created_at, p.nom AS plan_nom "
                                    "FROM PAIEMENT_ABONNEMENT pa "
                                    "JOIN ABONNEMENT a ON a.id = pa.abonnement_id "
                                    "JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id "
                                    "WHERE a.entreprise_id = ? ORDER BY pa.created_at DESC, pa.id DESC LIMIT 20",
                                    [=](const orm::Result &rh) {
                                        Json::Value paiements(Json::arrayValue);
                                        for (const auto &h : rh)
                                        {
                                            Json::Value j;
                                            j["id"] = (Json::UInt64)h["id"].as<uint64_t>();
                                            j["reference"] = h["reference_transaction"].as<std::string>();
                                            j["montant"] = h["montant"].as<double>();
                                            j["devise"] = h["devise"].as<std::string>();
                                            j["mode_paiement"] = h["mode_paiement"].as<std::string>();
                                            j["statut"] = h["statut"].as<std::string>();
                                            j["created_at"] = h["created_at"].as<std::string>();
                                            j["plan_nom"] = h["plan_nom"].as<std::string>();
                                            paiements.append(j);
                                        }
                                        (*corps)["paiements"] = paiements;
                                        callback(HttpResponse::newHttpJsonResponse(*corps));
                                    },
                                    erreurBd,
                                    entrepriseId);
                            },
                            erreurBd);
                    },
                    erreurBd,
                    entrepriseId);
            },
            erreurBd,
            entrepriseId, entrepriseId); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/abonnement/souscrire
// Corps : { plan_id }
// Crée un abonnement EN_ATTENTE (ou reprend celui déjà en attente pour ce plan)
// ------------------------------------------------------------
void AbonnementController::souscrire(const HttpRequestPtr &req,
                                     std::function<void(const HttpResponsePtr &)> &&callback,
                                     uint64_t entrepriseId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    uint64_t planId = entier(*json, "plan_id");
    if (planId == 0)
    {
        Json::Value e(Json::objectValue);
        e["plan_id"] = "Choisissez un plan.";
        callback(erreurValidation(e));
        return;
    }

    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               {
        auto erreurBd = [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); };

        // 1) Le plan doit exister, être actif et payant (le gratuit est déjà inclus)
        app().getDbClient()->execSqlAsync(
            "SELECT nom, prix, devise, duree_mois FROM PLAN_ABONNEMENT WHERE id = ? AND statut = 'ACTIF'",
            [=](const orm::Result &rp) {
                if (rp.empty())
                {
                    Json::Value e(Json::objectValue);
                    e["plan_id"] = "Ce plan n'existe pas.";
                    callback(erreurValidation(e));
                    return;
                }
                std::string planNom = rp[0]["nom"].as<std::string>();
                double prix = rp[0]["prix"].as<double>();
                std::string devise = rp[0]["devise"].as<std::string>();
                int duree = rp[0]["duree_mois"].as<int>();

                if (prix <= 0.0)
                {
                    Json::Value e(Json::objectValue);
                    e["plan_id"] = "Le plan gratuit est déjà inclus dans votre entreprise.";
                    callback(erreurValidation(e));
                    return;
                }

                // 2) Un abonnement est-il déjà en attente pour ce plan ?
                app().getDbClient()->execSqlAsync(
                    "SELECT id FROM ABONNEMENT WHERE entreprise_id = ? AND plan_id = ? AND statut = 'EN_ATTENTE' "
                    "ORDER BY id DESC LIMIT 1",
                    [=](const orm::Result &re) {
                        uint64_t existant = re.empty() ? 0 : re[0]["id"].as<uint64_t>();

                        // 3) Transaction : les autres demandes en attente sont abandonnées
                        app().getDbClient()->newTransactionAsync([=](const std::shared_ptr<orm::Transaction> &trans) {
                            if (!trans)
                            {
                                callback(erreur(k500InternalServerError, "Erreur serveur."));
                                return;
                            }
                            auto erreurTx = [trans, callback](const orm::DrogonDbException &e) {
                                trans->rollback();
                                erreurServeur(callback, e);
                            };

                            auto fin = [=](uint64_t abonnementId, bool cree) {
                                if (cree)
                                {
                                    Json::Value valeur;
                                    valeur["plan"] = planNom;
                                    valeur["montant"] = prix;
                                    valeur["statut"] = "EN_ATTENTE";
                                    audit(req, uid, entrepriseId, "ABONNEMENT_CREE", "ABONNEMENT", abonnementId, valeur);
                                }
                                Json::Value corps;
                                corps["message"] = "Abonnement en attente de paiement.";
                                corps["abonnement_id"] = (Json::UInt64)abonnementId;
                                corps["montant"] = prix;
                                corps["devise"] = devise;
                                callback(HttpResponse::newHttpJsonResponse(corps));
                            };

                            trans->execSqlAsync(
                                "UPDATE ABONNEMENT SET statut = 'RESILIE' "
                                "WHERE entreprise_id = ? AND statut = 'EN_ATTENTE' AND plan_id <> ?",
                                [=](const orm::Result &) {
                                    if (existant != 0)
                                    {
                                        // Reprise : on remet le montant et les dates à jour
                                        trans->execSqlAsync(
                                            "UPDATE ABONNEMENT SET montant = ?, date_debut = CURDATE(), "
                                            "date_fin = DATE_ADD(CURDATE(), INTERVAL ? MONTH) "
                                            "WHERE id = ? AND statut = 'EN_ATTENTE'",
                                            [=](const orm::Result &) { fin(existant, false); },
                                            erreurTx,
                                            prix, duree, existant);
                                        return;
                                    }

                                    trans->execSqlAsync(
                                        "INSERT INTO ABONNEMENT (entreprise_id, plan_id, date_debut, date_fin, "
                                        "statut, montant, periode) "
                                        "VALUES (?, ?, CURDATE(), DATE_ADD(CURDATE(), INTERVAL ? MONTH), 'EN_ATTENTE', ?, 'MENSUELLE')",
                                        [=](const orm::Result &ri) { fin(ri.insertId(), true); },
                                        erreurTx,
                                        entrepriseId, planId, duree, prix);
                                },
                                erreurTx,
                                entrepriseId, planId);
                        });
                    },
                    erreurBd,
                    entrepriseId, planId);
            },
            erreurBd,
            planId); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/abonnement/{abonnementId}/payer
// Corps : { mode_paiement, scenario? }
// Crée une tentative de paiement, interroge le simulateur, vérifie sa réponse côté serveur,
// puis active l'abonnement si (et seulement si) tout est cohérent.
// ------------------------------------------------------------
void AbonnementController::payer(const HttpRequestPtr &req,
                                 std::function<void(const HttpResponsePtr &)> &&callback,
                                 uint64_t entrepriseId,
                                 uint64_t abonnementId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string mode = texte(*json, "mode_paiement");
    std::string scenario = texte(*json, "scenario");
    if (scenario.empty())
        scenario = "SUCCES";

    Json::Value erreurs(Json::objectValue);
    if (!Paiement::modeValide(mode))
        erreurs["mode_paiement"] = "Choisissez un moyen de paiement.";
    if (!Paiement::scenarioValide(scenario))
        erreurs["scenario"] = "Scénario de test invalide.";
    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    // Sans simulation, il n'existe aucun moyen de payer : on n'active rien « sur parole »
    if (!Paiement::simulationActive())
    {
        callback(erreur(k503ServiceUnavailable,
                        "Le paiement en ligne n'est pas disponible : aucun opérateur n'est branché."));
        return;
    }

    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               { app().getDbClient()->execSqlAsync(
                     "SELECT a.statut, a.montant, p.nom AS plan_nom, p.devise "
                     "FROM ABONNEMENT a JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id "
                     "WHERE a.id = ? AND a.entreprise_id = ?",
                     [=](const orm::Result &r)
                     {
                         if (r.empty())
                         {
                             callback(erreur(k404NotFound, "Abonnement introuvable."));
                             return;
                         }
                         if (r[0]["statut"].as<std::string>() != "EN_ATTENTE")
                         {
                             callback(erreur(k409Conflict, "Cet abonnement n'est plus en attente de paiement."));
                             return;
                         }

                         // Le montant vient de la base (accepté à la souscription), jamais du navigateur
                         double montant = r[0]["montant"].as<double>();
                         std::string devise = r[0]["devise"].as<std::string>();
                         std::string planNom = r[0]["plan_nom"].as<std::string>();
                         std::string reference = "PAY-" + utils::getUuid();

                         app().getDbClient()->newTransactionAsync([=](const std::shared_ptr<orm::Transaction> &trans)
                                                                  {
                    if (!trans)
                    {
                        callback(erreur(k500InternalServerError, "Erreur serveur."));
                        return;
                    }
                    auto erreurTx = [trans, callback](const orm::DrogonDbException &e) {
                        trans->rollback();
                        erreurServeur(callback, e);
                    };

                    // 1) Les anciennes tentatives restées en attente sont annulées
                    trans->execSqlAsync(
                        "UPDATE PAIEMENT_ABONNEMENT SET statut = 'ANNULE' WHERE abonnement_id = ? AND statut = 'EN_ATTENTE'",
                        [=](const orm::Result &) {
                            // 2) Nouvelle tentative (référence unique garantie par la base)
                            trans->execSqlAsync(
                                "INSERT INTO PAIEMENT_ABONNEMENT (abonnement_id, reference_transaction, montant, "
                                "devise, mode_paiement, statut) VALUES (?, ?, ?, ?, ?, 'EN_ATTENTE')",
                                [=](const orm::Result &ri) {
                                    uint64_t paiementId = ri.insertId();

                                    // 3) Le prestataire (simulé) répond
                                    Json::Value rep = Paiement::simuler(reference, montant, devise, mode, scenario);

                                    // 4) Vérification côté serveur : référence, montant, devise, statut
                                    std::string raison = verifier(rep, reference, montant, devise);
                                    std::string resultat = raison.empty() ? rep["statut"].asString() : "REJET";
                                    std::string statutPaiement =
                                        (resultat == "SUCCES") ? "REUSSI" : (resultat == "ANNULE") ? "ANNULE" : "ECHOUE";

                                    Json::Value stock = rep;
                                    if (!raison.empty())
                                        stock["rejet"] = raison;
                                    std::string donnees = enJson(stock);

                                    // Dernière étape : audit, notification et réponse
                                    auto terminer = [=]() {
                                        Json::Value valeur;
                                        valeur["reference"] = reference;
                                        valeur["montant"] = montant;
                                        valeur["devise"] = devise;
                                        valeur["mode_paiement"] = mode;
                                        valeur["plan"] = planNom;
                                        if (!raison.empty())
                                            valeur["rejet"] = raison;

                                        std::string message;
                                        if (resultat == "SUCCES")
                                        {
                                            audit(req, uid, entrepriseId, "PAIEMENT_REUSSI", "PAIEMENT_ABONNEMENT", paiementId, valeur);
                                            Json::Value activation;
                                            activation["plan"] = planNom;
                                            activation["statut"] = "ACTIF";
                                            audit(req, uid, entrepriseId, "ABONNEMENT_ACTIVE", "ABONNEMENT", abonnementId, activation);
                                            message = "Paiement confirmé : le plan « " + planNom + " » est actif.";
                                            notifierEntreprise(uid, entrepriseId, "Paiement confirmé", message, "ABONNEMENT", lienAbonnement(entrepriseId));
                                            notifierAdminGeneral("Paiement d'abonnement",
                                                                planNom + " : " + std::to_string(static_cast<long long>(montant)) + " " + devise + " (simulation).",
                                                                "ABONNEMENT",
                                                                "/admin/paiements");
                                        }
                                        else if (resultat == "ANNULE")
                                        {
                                            audit(req, uid, entrepriseId, "PAIEMENT_ANNULE", "PAIEMENT_ABONNEMENT", paiementId, valeur);
                                            message = "Paiement annulé. Vous pouvez réessayer.";
                                            notifierEntreprise(uid, entrepriseId, "Paiement annulé", message, "ABONNEMENT", lienAbonnement(entrepriseId));
                                        }
                                        else if (resultat == "REJET")
                                        {
                                            audit(req, uid, entrepriseId, "PAIEMENT_REJETE", "PAIEMENT_ABONNEMENT", paiementId, valeur);
                                            message = "Paiement rejeté : la réponse du prestataire ne correspond pas à la demande (" +
                                                      raison + "). Rien n'a été activé.";
                                            notifierEntreprise(uid, entrepriseId, "Paiement rejeté", message, "ABONNEMENT", lienAbonnement(entrepriseId));
                                        }
                                        else
                                        {
                                            audit(req, uid, entrepriseId, "PAIEMENT_ECHOUE", "PAIEMENT_ABONNEMENT", paiementId, valeur);
                                            message = "Paiement refusé : " + rep["message"].asString();
                                            notifierEntreprise(uid, entrepriseId, "Paiement échoué", message, "ABONNEMENT", lienAbonnement(entrepriseId));
                                        }

                                        Json::Value corps;
                                        corps["message"] = message;
                                        corps["statut"] = statutPaiement;
                                        corps["reference"] = reference;
                                        corps["paiement_id"] = (Json::UInt64)paiementId;
                                        callback(HttpResponse::newHttpJsonResponse(corps));
                                    };

                                    // 5) Résultat de la tentative (une tentative ne se traite qu'une fois)
                                    trans->execSqlAsync(
                                        "UPDATE PAIEMENT_ABONNEMENT SET statut = ?, date_paiement = NOW(), "
                                        "donnees_transaction = ? WHERE id = ? AND statut = 'EN_ATTENTE'",
                                        [=](const orm::Result &rp) {
                                            if (rp.affectedRows() == 0)
                                            {
                                                trans->rollback();
                                                callback(erreur(k409Conflict, "Cette tentative de paiement a déjà été traitée."));
                                                return;
                                            }
                                            if (statutPaiement != "REUSSI")
                                            {
                                                terminer();
                                                return;
                                            }

                                            // 6) Activation de l'abonnement : début aujourd'hui, fin selon la durée du plan
                                            trans->execSqlAsync(
                                                "UPDATE ABONNEMENT a JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id "
                                                "SET a.statut = 'ACTIF', a.date_debut = CURDATE(), "
                                                "a.date_fin = DATE_ADD(CURDATE(), INTERVAL p.duree_mois MONTH) "
                                                "WHERE a.id = ? AND a.statut = 'EN_ATTENTE'",
                                                [=](const orm::Result &ra) {
                                                    if (ra.affectedRows() == 0)
                                                    {
                                                        trans->rollback();
                                                        callback(erreur(k409Conflict, "L'abonnement a changé entre-temps."));
                                                        return;
                                                    }

                                                    // 7) L'abonnement précédent est remplacé
                                                    trans->execSqlAsync(
                                                        "UPDATE ABONNEMENT SET statut = 'RESILIE' "
                                                        "WHERE entreprise_id = ? AND statut = 'ACTIF' AND id <> ?",
                                                        [=](const orm::Result &) { terminer(); },
                                                        erreurTx,
                                                        entrepriseId, abonnementId);
                                                },
                                                erreurTx,
                                                abonnementId);
                                        },
                                        erreurTx,
                                        statutPaiement, donnees, paiementId);
                                },
                                erreurTx,
                                abonnementId, reference, montant, devise, mode);
                        },
                        erreurTx,
                        abonnementId); });
                     },
                     [callback](const orm::DrogonDbException &e)
                     { erreurServeur(callback, e); },
                     abonnementId, entrepriseId); });
}

// ------------------------------------------------------------
// POST /api/v1/simulateur/paiement
// Corps : { reference, montant, devise?, mode_paiement, scenario? }
// Simulateur JSON seul, pour les tests (curl). Il ne modifie rien en base.
// ------------------------------------------------------------
void AbonnementController::simulateur(const HttpRequestPtr &req,
                                      std::function<void(const HttpResponsePtr &)> &&callback)
{
    if (!Paiement::simulationActive())
    {
        callback(erreur(k404NotFound, "Le simulateur de paiement est désactivé."));
        return;
    }

    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    std::string reference = texte(*json, "reference");
    std::string devise = texte(*json, "devise");
    std::string mode = texte(*json, "mode_paiement");
    std::string scenario = texte(*json, "scenario");
    if (devise.empty())
        devise = "XAF";
    if (scenario.empty())
        scenario = "SUCCES";
    double montant = (*json)["montant"].isNumeric() ? (*json)["montant"].asDouble() : -1.0;

    Json::Value erreurs(Json::objectValue);
    if (reference.empty())
        erreurs["reference"] = "La référence est obligatoire.";
    if (montant < 0.0)
        erreurs["montant"] = "Le montant est obligatoire.";
    if (!Paiement::modeValide(mode))
        erreurs["mode_paiement"] = "Mode de paiement invalide.";
    if (!Paiement::scenarioValide(scenario))
        erreurs["scenario"] = "Scénario invalide.";
    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    callback(HttpResponse::newHttpJsonResponse(Paiement::simuler(reference, montant, devise, mode, scenario)));
}
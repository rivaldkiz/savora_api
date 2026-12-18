#include "EntrepriseController.h"
#include "../utils/Outils.h"
#include <regex>

using namespace drogon;
using namespace Outils;

// ------------------------------------------------------------
// POST /api/v1/entreprises
// Corps : { nom, nom_commercial?, secteur_activite?, email?, telephone?, ville?, adresse? }
// ------------------------------------------------------------
void EntrepriseController::creer(const HttpRequestPtr &req,
                                 std::function<void(const HttpResponsePtr &)> &&callback)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string nom = texte(*json, "nom");
    std::string nomCommercial = texte(*json, "nom_commercial");
    std::string secteur = texte(*json, "secteur_activite");
    std::string email = texte(*json, "email");
    std::string telephone = texte(*json, "telephone");
    std::string ville = texte(*json, "ville");
    std::string adresse = texte(*json, "adresse");

    // 1) Validation des champs (seul le nom est obligatoire)
    Json::Value erreurs(Json::objectValue);
    if (nom.empty())
        erreurs["nom"] = "Le nom de l'entreprise est obligatoire.";
    else if (nom.size() > 150)
        erreurs["nom"] = "Le nom est trop long (150 caractères maximum).";
    if (nomCommercial.size() > 150)
        erreurs["nom_commercial"] = "Le nom commercial est trop long.";
    if (secteur.size() > 120)
        erreurs["secteur_activite"] = "Le secteur d'activité est trop long.";
    if (!email.empty() && (email.size() > 180 || !std::regex_match(email, std::regex("^\\S+@\\S+\\.\\S+$"))))
        erreurs["email"] = "Adresse e-mail invalide.";
    if (!telephone.empty() && !std::regex_match(telephone, std::regex("^\\+237[0-9]{9}$")))
        erreurs["telephone"] = "Le numéro doit contenir 9 chiffres après +237.";
    if (ville.size() > 100)
        erreurs["ville"] = "Le nom de la ville est trop long.";
    if (adresse.size() > 255)
        erreurs["adresse"] = "L'adresse est trop longue.";

    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    auto erreurBd = [callback](const orm::DrogonDbException &e)
    { erreurServeur(callback, e); };

    // 2) Une seule entreprise par compte pour le moment
    app().getDbClient()->execSqlAsync(
        "SELECT m.entreprise_id FROM MEMBRE_ENTREPRISE m "
        "WHERE m.utilisateur_id = ? AND m.role = 'ADMIN_ENTREPRISE' LIMIT 1",
        [=](const orm::Result &r)
        {
            if (!r.empty())
            {
                callback(erreur(k409Conflict,
                                "Vous avez déjà enregistré une entreprise. "
                                "Une seule entreprise par compte est autorisée pour le moment."));
                return;
            }
            // 3) Transaction : entreprise + adhésion de l'administrateur + abonnement gratuit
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

                trans->execSqlAsync(
                    "INSERT INTO ENTREPRISE (nom, nom_commercial, email, telephone, adresse, ville, secteur_activite) "
                    "VALUES (?, NULLIF(?, ''), NULLIF(?, ''), NULLIF(?, ''), NULLIF(?, ''), NULLIF(?, ''), NULLIF(?, ''))",
                    [=](const orm::Result &res) {
                        uint64_t entId = res.insertId();

                        trans->execSqlAsync(
                            "INSERT INTO MEMBRE_ENTREPRISE (entreprise_id, utilisateur_id, role) "
                            "VALUES (?, ?, 'ADMIN_ENTREPRISE')",
                            [=](const orm::Result &rm) {
                                uint64_t membreId = rm.insertId();

                                // Abonnement gratuit : dates calculées d'après la durée du plan
                                trans->execSqlAsync(
                                    "INSERT INTO ABONNEMENT (entreprise_id, plan_id, date_debut, date_fin, statut, montant, periode) "
                                    "SELECT ?, p.id, CURDATE(), DATE_ADD(CURDATE(), INTERVAL p.duree_mois MONTH), "
                                    "'ACTIF', 0, 'MENSUELLE' FROM PLAN_ABONNEMENT p WHERE p.code = 'GRATUIT'",
                                    [=](const orm::Result &ra) {
                                        if (ra.affectedRows() == 0)
                                        {
                                            trans->rollback();
                                            callback(erreur(k500InternalServerError,
                                                            "Le plan gratuit n'existe pas dans la base de données."));
                                            return;
                                        }
                                        uint64_t abonnementId = ra.insertId();

                                        // Audit
                                        Json::Value valeurEntreprise;
                                        valeurEntreprise["nom"] = nom;
                                        valeurEntreprise["secteur_activite"] = secteur;
                                        valeurEntreprise["ville"] = ville;
                                        audit(req, uid, entId, "ENTREPRISE_CREEE", "ENTREPRISE", entId, valeurEntreprise);

                                        Json::Value valeurMembre;
                                        valeurMembre["utilisateur_id"] = (Json::UInt64)uid;
                                        valeurMembre["role"] = "ADMIN_ENTREPRISE";
                                        audit(req, uid, entId, "MEMBRE_AJOUTE", "MEMBRE_ENTREPRISE", membreId, valeurMembre);

                                        Json::Value valeurAbonnement;
                                        valeurAbonnement["plan"] = "GRATUIT";
                                        valeurAbonnement["statut"] = "ACTIF";
                                        audit(req, uid, entId, "ABONNEMENT_CREE", "ABONNEMENT", abonnementId, valeurAbonnement);

                                        notifierEntreprise(uid,
                                                            entId,
                                                            "Entreprise enregistrée",
                                                            nom + " est enregistrée. Vous en êtes l'administrateur ; le plan gratuit est activé.",
                                                            "ENTREPRISE",
                                                            "/entreprise/" + std::to_string(entId));
                                        notifierAdminGeneral("Nouvelle entreprise", nom + " vient de s'enregistrer.", "ENTREPRISE", "/admin/entreprises");
                                        Json::Value corps;
                                        corps["message"] = "Entreprise créée.";
                                        corps["id"] = (Json::UInt64)entId;
                                        corps["nom"] = nom;
                                        auto resp = HttpResponse::newHttpJsonResponse(corps);
                                        resp->setStatusCode(k201Created);
                                        callback(resp);
                                    },
                                    erreurTx,
                                    entId);
                            },
                            erreurTx,
                            entId, uid);
                    },
                    erreurTx,
                    nom, nomCommercial, email, telephone, adresse, ville, secteur); });
        },
        erreurBd,
        uid, nom);
}
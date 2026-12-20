#include "MembreController.h"
#include "../utils/Outils.h"
#include <regex>

using namespace drogon;
using namespace Outils;

// ------------------------------------------------------------
// Utilitaires propres à ce fichier
// ------------------------------------------------------------

static const std::vector<std::string> ROLES_ADMIN = {"ADMIN_ENTREPRISE"};

// Rôles que l'administrateur peut attribuer
static bool roleGerable(const std::string &role)
{
    return role == "AGENT_SAV" || role == "TECHNICIEN";
}

static std::string libelleRole(const std::string &role)
{
    if (role == "ADMIN_ENTREPRISE")
        return "administrateur";
    if (role == "AGENT_SAV")
        return "agent SAV";
    if (role == "TECHNICIEN")
        return "technicien";
    return role;
}

// Texte de la colonne, ou null JSON si la valeur est NULL en base
static Json::Value texteOuNull(const orm::Row &ligne, const char *colonne)
{
    if (ligne[colonne].isNull())
        return Json::Value();
    return Json::Value(ligne[colonne].as<std::string>());
}

// Plan de l'entreprise et nombre de membres actifs, puis appelle suite(plan, max, actifs).
// max vaut -1 quand le plan n'a pas de limite.
static void chargerQuota(uint64_t entrepriseId,
                         const std::function<void(const HttpResponsePtr &)> &callback,
                         const std::function<void(const std::string &, int64_t, int64_t)> &suite)
{
    app().getDbClient()->execSqlAsync(
        "SELECT p.nom, p.max_utilisateurs, "
        "       (SELECT COUNT(*) FROM MEMBRE_ENTREPRISE WHERE entreprise_id = ? AND statut = 'ACTIF') AS actifs "
        "FROM ABONNEMENT a JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id "
        "WHERE a.entreprise_id = ? AND a.statut = 'ACTIF' ORDER BY a.date_fin DESC LIMIT 1",
        [callback, suite](const orm::Result &r)
        {
            if (r.empty())
            {
                callback(erreur(k409Conflict, "Aucun abonnement actif pour cette entreprise."));
                return;
            }
            int64_t max = r[0]["max_utilisateurs"].isNull() ? -1 : r[0]["max_utilisateurs"].as<int64_t>();
            suite(r[0]["nom"].as<std::string>(), max, r[0]["actifs"].as<int64_t>());
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        entrepriseId, entrepriseId);
}

// Réponse d'erreur « limite du plan atteinte »
static HttpResponsePtr erreurLimite(const std::string &plan, int64_t max)
{
    return erreur(k409Conflict,
                  "Votre plan « " + plan + " » est limité à " + std::to_string(max) +
                      " membres. Désactivez un membre ou passez à un plan supérieur.");
}

// ------------------------------------------------------------
// GET /api/v1/entreprises/{id}/equipe
// Tous les membres (actifs et inactifs) + plan et quota
// ------------------------------------------------------------
void MembreController::liste(const HttpRequestPtr &req,
                             std::function<void(const HttpResponsePtr &)> &&callback,
                             uint64_t entrepriseId)
{
    uint64_t uid = idUtilisateur(req);

    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               {
        auto db = app().getDbClient();
        auto erreurBd = [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); };

        db->execSqlAsync(
            "SELECT m.id, m.role, m.statut, m.date_adhesion, u.nom, u.email, u.photo, u.telephone, "
            "       (m.utilisateur_id = ?) AS est_moi, "
            "       (SELECT COUNT(*) FROM TICKET t WHERE t.membre_assigne_id = m.id "
            "         AND t.statut IN ('OUVERT', 'EN_COURS', 'EN_ATTENTE_CLIENT')) AS tickets_en_cours "
            "FROM MEMBRE_ENTREPRISE m JOIN UTILISATEUR u ON u.id = m.utilisateur_id "
            "WHERE m.entreprise_id = ? "
            "ORDER BY (m.statut = 'ACTIF') DESC, "
            "         FIELD(m.role, 'ADMIN_ENTREPRISE', 'AGENT_SAV', 'TECHNICIEN'), u.nom",
            [=](const orm::Result &r) {
                Json::Value liste(Json::arrayValue);
                int64_t actifs = 0;
                for (const auto &l : r)
                {
                    Json::Value m;
                    m["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                    m["nom"] = l["nom"].as<std::string>();
                    m["email"] = l["email"].as<std::string>();
                    m["telephone"] = texteOuNull(l, "telephone");
                    m["role"] = l["role"].as<std::string>();
                    m["statut"] = l["statut"].as<std::string>();
                    // m["photo"] = texteOuNull(l, "photo");
                    m["photo"] = l["photo"].isNull() ? Json::Value() : Json::Value(l["photo"].as<std::string>());
                    m["date_adhesion"] = texteOuNull(l, "date_adhesion");
                    m["est_moi"] = l["est_moi"].as<int>() != 0;
                    m["tickets_en_cours"] = (Json::Int64)l["tickets_en_cours"].as<int64_t>();
                    liste.append(m);
                    if (l["statut"].as<std::string>() == "ACTIF")
                        ++actifs;
                }

                auto corps = std::make_shared<Json::Value>();
                (*corps)["membres"] = liste;

                db->execSqlAsync(
                    "SELECT p.nom, p.max_utilisateurs FROM ABONNEMENT a "
                    "JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id "
                    "WHERE a.entreprise_id = ? AND a.statut = 'ACTIF' ORDER BY a.date_fin DESC LIMIT 1",
                    [=](const orm::Result &rp) {
                        Json::Value plan;
                        plan["nom"] = rp.empty() ? Json::Value() : Json::Value(rp[0]["nom"].as<std::string>());
                        plan["max_utilisateurs"] = (rp.empty() || rp[0]["max_utilisateurs"].isNull())
                                                       ? Json::Value()
                                                       : Json::Value(rp[0]["max_utilisateurs"].as<int>());
                        plan["actifs"] = (Json::Int64)actifs;
                        (*corps)["plan"] = plan;
                        callback(HttpResponse::newHttpJsonResponse(*corps));
                    },
                    erreurBd,
                    entrepriseId);
            },
            erreurBd,
            uid, entrepriseId); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/equipe
// Corps : { email, role }  (le compte SAVora doit déjà exister)
// ------------------------------------------------------------
void MembreController::ajouter(const HttpRequestPtr &req,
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
    std::string email = texte(*json, "email");
    std::string role = texte(*json, "role");

    Json::Value erreurs(Json::objectValue);
    if (email.empty() || email.size() > 180 || !std::regex_match(email, std::regex("^\\S+@\\S+\\.\\S+$")))
        erreurs["email"] = "Adresse e-mail invalide.";
    if (!roleGerable(role))
        erreurs["role"] = "Choisissez un rôle : agent SAV ou technicien.";
    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               {
        auto erreurBd = [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); };

        // 1) Le compte existe-t-il, et est-il déjà membre ?
        app().getDbClient()->execSqlAsync(
            "SELECT u.id, u.nom, u.statut, e.nom AS entreprise_nom, "
            "       m.id AS membre_id, m.statut AS membre_statut "
            "FROM UTILISATEUR u "
            "JOIN ENTREPRISE e ON e.id = ? "
            "LEFT JOIN MEMBRE_ENTREPRISE m ON m.utilisateur_id = u.id AND m.entreprise_id = e.id "
            "WHERE LOWER(u.email) = LOWER(?)",
            [=](const orm::Result &r) {
                if (r.empty())
                {
                    Json::Value e(Json::objectValue);
                    e["email"] = "Aucun compte SAVora avec cette adresse : la personne doit d'abord créer son compte.";
                    callback(erreurValidation(e));
                    return;
                }
                if (r[0]["statut"].as<std::string>() != "ACTIF")
                {
                    Json::Value e(Json::objectValue);
                    e["email"] = "Ce compte est désactivé.";
                    callback(erreurValidation(e));
                    return;
                }
                if (!r[0]["membre_id"].isNull() && r[0]["membre_statut"].as<std::string>() == "ACTIF")
                {
                    Json::Value e(Json::objectValue);
                    e["email"] = "Cette personne est déjà membre de votre entreprise.";
                    auto resp = erreurValidation(e);
                    resp->setStatusCode(k409Conflict);
                    callback(resp);
                    return;
                }

                uint64_t cibleUserId = r[0]["id"].as<uint64_t>();
                std::string cibleNom = r[0]["nom"].as<std::string>();
                std::string entNom = r[0]["entreprise_nom"].as<std::string>();
                uint64_t membreExistant = r[0]["membre_id"].isNull() ? 0 : r[0]["membre_id"].as<uint64_t>();

                // 2) La limite du plan
                chargerQuota(entrepriseId, callback, [=](const std::string &plan, int64_t max, int64_t actifs) {
                    if (max >= 0 && actifs >= max)
                    {
                        callback(erreurLimite(plan, max));
                        return;
                    }

                    // 3) Ajout (ou réactivation d'une adhésion désactivée)
                    auto termine = [=](uint64_t membreId) {
                        Json::Value valeur;
                        valeur["utilisateur_id"] = (Json::UInt64)cibleUserId;
                        valeur["nom"] = cibleNom;
                        valeur["role"] = role;
                        valeur["reactivation"] = membreExistant != 0;
                        audit(req, uid, entrepriseId, "MEMBRE_AJOUTE", "MEMBRE_ENTREPRISE", membreId, valeur);

                        notifierEntreprise(cibleUserId, 
                                 entrepriseId,
                                 "Vous avez rejoint " + entNom,
                                 "Vous êtes " + libelleRole(role) + " de l'entreprise " + entNom + ".",
                                 "ENTREPRISE",
                                 "/entreprise/" + std::to_string(entrepriseId));

                        Json::Value corps;
                        corps["message"] = cibleNom + " a été ajouté(e) comme " + libelleRole(role) + ".";
                        corps["id"] = (Json::UInt64)membreId;
                        auto resp = HttpResponse::newHttpJsonResponse(corps);
                        resp->setStatusCode(k201Created);
                        callback(resp);
                    };

                    if (membreExistant != 0)
                    {
                        app().getDbClient()->execSqlAsync(
                            "UPDATE MEMBRE_ENTREPRISE SET role = ?, statut = 'ACTIF', date_adhesion = NOW() "
                            "WHERE id = ? AND entreprise_id = ?",
                            [=](const orm::Result &) { termine(membreExistant); },
                            erreurBd,
                            role, membreExistant, entrepriseId);
                    }
                    else
                    {
                        app().getDbClient()->execSqlAsync(
                            "INSERT INTO MEMBRE_ENTREPRISE (entreprise_id, utilisateur_id, role) VALUES (?, ?, ?)",
                            [=](const orm::Result &res) { termine(res.insertId()); },
                            erreurBd,
                            entrepriseId, cibleUserId, role);
                    }
                });
            },
            erreurBd,
            entrepriseId, email); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/equipe/{membreId}/role
// Corps : { role }  (AGENT_SAV ou TECHNICIEN)
// ------------------------------------------------------------
void MembreController::changerRole(const HttpRequestPtr &req,
                                   std::function<void(const HttpResponsePtr &)> &&callback,
                                   uint64_t entrepriseId,
                                   uint64_t membreId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string nouveauRole = texte(*json, "role");
    if (!roleGerable(nouveauRole))
    {
        Json::Value e(Json::objectValue);
        e["role"] = "Choisissez un rôle : agent SAV ou technicien.";
        callback(erreurValidation(e));
        return;
    }

    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               { app().getDbClient()->execSqlAsync(
                     "SELECT m.role, m.utilisateur_id, u.nom FROM MEMBRE_ENTREPRISE m "
                     "JOIN UTILISATEUR u ON u.id = m.utilisateur_id WHERE m.id = ? AND m.entreprise_id = ?",
                     [=](const orm::Result &r)
                     {
                         if (r.empty())
                         {
                             callback(erreur(k404NotFound, "Membre introuvable."));
                             return;
                         }
                         std::string ancienRole = r[0]["role"].as<std::string>();
                         uint64_t cibleUserId = r[0]["utilisateur_id"].as<uint64_t>();
                         std::string cibleNom = r[0]["nom"].as<std::string>();

                         if (ancienRole == "ADMIN_ENTREPRISE")
                         {
                             callback(erreur(k403Forbidden, "Le rôle d'un administrateur ne peut pas être modifié."));
                             return;
                         }
                         if (ancienRole == nouveauRole)
                         {
                             Json::Value corps;
                             corps["message"] = "Ce rôle est déjà attribué.";
                             callback(HttpResponse::newHttpJsonResponse(corps));
                             return;
                         }

                         app().getDbClient()->execSqlAsync(
                             "UPDATE MEMBRE_ENTREPRISE SET role = ? WHERE id = ? AND entreprise_id = ?",
                             [=](const orm::Result &)
                             {
                                 Json::Value valeur;
                                 valeur["utilisateur_id"] = (Json::UInt64)cibleUserId;
                                 valeur["ancien_role"] = ancienRole;
                                 valeur["nouveau_role"] = nouveauRole;
                                 audit(req, uid, entrepriseId, "MEMBRE_ROLE", "MEMBRE_ENTREPRISE", membreId, valeur);

                                 notifierEntreprise(cibleUserId, entrepriseId,
                                                    "Votre rôle a changé",
                                                    "Vous êtes maintenant " + libelleRole(nouveauRole) + ".",
                                                    "ENTREPRISE",
                                                    "/entreprise/" + std::to_string(entrepriseId));

                                 Json::Value corps;
                                 corps["message"] = cibleNom + " est maintenant " + libelleRole(nouveauRole) + ".";
                                 callback(HttpResponse::newHttpJsonResponse(corps));
                             },
                             [callback](const orm::DrogonDbException &e)
                             { erreurServeur(callback, e); },
                             nouveauRole, membreId, entrepriseId);
                     },
                     [callback](const orm::DrogonDbException &e)
                     { erreurServeur(callback, e); },
                     membreId, entrepriseId); });
}

// ------------------------------------------------------------
// POST /api/v1/entreprises/{id}/equipe/{membreId}/statut
// Corps : { statut }  (ACTIF ou INACTIF)
// ------------------------------------------------------------
void MembreController::changerStatut(const HttpRequestPtr &req,
                                     std::function<void(const HttpResponsePtr &)> &&callback,
                                     uint64_t entrepriseId,
                                     uint64_t membreId)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string nouveauStatut = texte(*json, "statut");
    if (nouveauStatut != "ACTIF" && nouveauStatut != "INACTIF")
    {
        Json::Value e(Json::objectValue);
        e["statut"] = "Statut invalide.";
        callback(erreurValidation(e));
        return;
    }

    avecMembre(req, entrepriseId, ROLES_ADMIN, callback, [=](const Membre &)
               {
        auto erreurBd = [callback](const orm::DrogonDbException &e) { erreurServeur(callback, e); };

        app().getDbClient()->execSqlAsync(
                        "SELECT m.role, m.statut, m.utilisateur_id, u.nom, e.nom AS entreprise_nom FROM MEMBRE_ENTREPRISE m "
                        "JOIN UTILISATEUR u ON u.id = m.utilisateur_id "
                        "JOIN ENTREPRISE e ON e.id = m.entreprise_id WHERE m.id = ? AND m.entreprise_id = ?",
            [=](const orm::Result &r) {
                if (r.empty())
                {
                    callback(erreur(k404NotFound, "Membre introuvable."));
                    return;
                }
                std::string role = r[0]["role"].as<std::string>();
                std::string statutActuel = r[0]["statut"].as<std::string>();
                uint64_t cibleUserId = r[0]["utilisateur_id"].as<uint64_t>();
                std::string cibleNom = r[0]["nom"].as<std::string>();
                std::string entNom = r[0]["entreprise"].as<std::string>();

                if (role == "ADMIN_ENTREPRISE")
                {
                    callback(erreur(k403Forbidden, "Un administrateur ne peut pas être désactivé."));
                    return;
                }
                if (statutActuel == nouveauStatut)
                {
                    Json::Value corps;
                    corps["message"] = "Le membre a déjà ce statut.";
                    callback(HttpResponse::newHttpJsonResponse(corps));
                    return;
                }

                // ---- Réactivation : la limite du plan s'applique de nouveau
                if (nouveauStatut == "ACTIF")
                {
                    chargerQuota(entrepriseId, callback, [=](const std::string &plan, int64_t max, int64_t actifs) {
                        if (max >= 0 && actifs >= max)
                        {
                            callback(erreurLimite(plan, max));
                            return;
                        }
                        app().getDbClient()->execSqlAsync(
                            "UPDATE MEMBRE_ENTREPRISE SET statut = 'ACTIF' WHERE id = ? AND entreprise_id = ?",
                            [=](const orm::Result &) {
                                Json::Value valeur;
                                valeur["utilisateur_id"] = (Json::UInt64)cibleUserId;
                                valeur["role"] = role;
                                audit(req, uid, entrepriseId, "MEMBRE_REACTIVE", "MEMBRE_ENTREPRISE", membreId, valeur);
                                notifier(cibleUserId,
                                         "Accès rétabli",
                                         "Votre accès à l'espace entreprise a été réactivé.",
                                         "ENTREPRISE",
                                         "/entreprise/" + std::to_string(entrepriseId));

                                Json::Value corps;
                                corps["message"] = cibleNom + " est de nouveau actif(ve).";
                                callback(HttpResponse::newHttpJsonResponse(corps));
                            },
                            erreurBd,
                            membreId, entrepriseId);
                    });
                    return;
                }

                // ---- Désactivation : tickets en cours remis à traiter + statut, en une transaction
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

                    // 1) L'historique d'abord (il lit encore les anciens statuts)
                    trans->execSqlAsync(
                        "INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, ancien_statut, "
                        "nouveau_statut, commentaire) "
                        "SELECT id, ?, 'AFFECTATION', statut, 'OUVERT', 'Membre désactivé : ticket remis à traiter' "
                        "FROM TICKET WHERE entreprise_id = ? AND membre_assigne_id = ? "
                        "AND statut IN ('OUVERT', 'EN_COURS', 'EN_ATTENTE_CLIENT')",
                        [=](const orm::Result &) {
                            // 2) Les tickets repartent dans « À traiter »
                            trans->execSqlAsync(
                                "UPDATE TICKET SET membre_assigne_id = NULL, statut = 'OUVERT' "
                                "WHERE entreprise_id = ? AND membre_assigne_id = ? "
                                "AND statut IN ('OUVERT', 'EN_COURS', 'EN_ATTENTE_CLIENT')",
                                [=](const orm::Result &rt) {
                                    int64_t remis = (int64_t)rt.affectedRows();

                                    // 3) Le membre est désactivé
                                    trans->execSqlAsync(
                                        "UPDATE MEMBRE_ENTREPRISE SET statut = 'INACTIF' WHERE id = ? AND entreprise_id = ?",
                                        [=](const orm::Result &) {
                                            Json::Value valeur;
                                            valeur["utilisateur_id"] = (Json::UInt64)cibleUserId;
                                            valeur["role"] = role;
                                            valeur["tickets_remis_a_traiter"] = (Json::Int64)remis;
                                            audit(req, uid, entrepriseId, "MEMBRE_DESACTIVE", "MEMBRE_ENTREPRISE", membreId, valeur);
                                            notifierEntreprise(cibleUserId, entrepriseId,
                                                     "Accès retiré",
                                                     "Votre accès à l'espace entreprise a été désactivé.",
                                                     "ENTREPRISE");

                                            Json::Value corps;
                                            corps["message"] = cibleNom + " est désactivé(e)." +
                                                               (remis > 0 ? " " + std::to_string(remis) +
                                                                                " ticket(s) remis dans « À traiter »."
                                                                          : "");
                                            callback(HttpResponse::newHttpJsonResponse(corps));
                                        },
                                        erreurTx,
                                        membreId, entrepriseId);
                                },
                                erreurTx,
                                entrepriseId, membreId);
                        },
                        erreurTx,
                        uid, entrepriseId, membreId);
                });
            },
            erreurBd,
            membreId, entrepriseId); });
}
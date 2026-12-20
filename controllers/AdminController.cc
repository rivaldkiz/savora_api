#include "AdminController.h"
#include "../utils/Outils.h"
#include <regex>
#include <sstream>

using namespace drogon;
using namespace Outils;

// Les entreprises « normales » : on exclut SAVora, l'entreprise de l'administrateur général
static const std::string SANS_ADMIN_GENERAL =
    "NOT EXISTS (SELECT 1 FROM MEMBRE_ENTREPRISE x WHERE x.entreprise_id = e.id AND x.role = 'ADMIN_GENERAL')";

static Json::Value texteOuNull(const orm::Row &ligne, const char *colonne)
{
    if (ligne[colonne].isNull())
        return Json::Value();
    return Json::Value(ligne[colonne].as<std::string>());
}

// Colonne JSON lue comme une valeur JSON ; null si absente ou invalide
static Json::Value jsonDepuisTexte(const orm::Row &ligne, const char *colonne)
{
    if (ligne[colonne].isNull())
        return Json::Value();
    Json::CharReaderBuilder constructeur;
    std::string erreurs;
    std::istringstream flux(ligne[colonne].as<std::string>());
    Json::Value valeur;
    if (Json::parseFromStream(constructeur, flux, &valeur, &erreurs))
        return valeur;
    return Json::Value();
}

// Liste de textes d'une colonne JSON (tableau vide si absente ou invalide)
static Json::Value listeDepuisJson(const orm::Row &ligne, const char *colonne)
{
    Json::Value valeur = jsonDepuisTexte(ligne, colonne);
    return valeur.isArray() ? valeur : Json::Value(Json::arrayValue);
}

// Notification de l'espace client des administrateurs d'une entreprise
static void notifierAdminsEntreprise(uint64_t entrepriseId, const std::string &titre, const std::string &message)
{
    app().getDbClient()->execSqlAsync(
        "INSERT INTO NOTIFICATION (utilisateur_id, entreprise_id, titre, message, type, lien) "
        "SELECT m.utilisateur_id, NULL, ?, ?, 'ENTREPRISE', NULL FROM MEMBRE_ENTREPRISE m "
        "WHERE m.entreprise_id = ? AND m.role = 'ADMIN_ENTREPRISE' AND m.statut = 'ACTIF'",
        [](const orm::Result &) {},
        [](const orm::DrogonDbException &e)
        { LOG_ERROR << "Notification : " << e.base().what(); },
        titre, message, entrepriseId);
}

// ------------------------------------------------------------
// GET /api/v1/admin/tableau-de-bord
// ------------------------------------------------------------
void AdminController::tableau(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback)
{
    auto db = app().getDbClient();
    auto erreurBd = [callback](const orm::DrogonDbException &e)
    { erreurServeur(callback, e); };
    auto corps = std::make_shared<Json::Value>();

    // 3) Dernières entreprises enregistrées
    auto etapeEntreprises = [=]()
    {
        db->execSqlAsync(
            "SELECT e.id, e.nom, e.ville, e.statut, e.created_at, p.nom AS plan_nom "
            "FROM ENTREPRISE e "
            "LEFT JOIN ABONNEMENT a ON a.entreprise_id = e.id AND a.statut = 'ACTIF' "
            "LEFT JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id "
            "WHERE " +
                SANS_ADMIN_GENERAL + " ORDER BY e.created_at DESC, e.id DESC LIMIT 5",
            [=](const orm::Result &r)
            {
                Json::Value liste(Json::arrayValue);
                for (const auto &l : r)
                {
                    Json::Value e;
                    e["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                    e["nom"] = l["nom"].as<std::string>();
                    e["ville"] = texteOuNull(l, "ville");
                    e["statut"] = l["statut"].as<std::string>();
                    e["created_at"] = l["created_at"].as<std::string>();
                    e["plan_nom"] = texteOuNull(l, "plan_nom");
                    liste.append(e);
                }
                (*corps)["dernieres_entreprises"] = liste;
                callback(HttpResponse::newHttpJsonResponse(*corps));
            },
            erreurBd);
    };

    // 2) Répartition des abonnements actifs par plan
    auto etapePlans = [=]()
    {
        db->execSqlAsync(
            "SELECT p.nom, p.code, p.prix, COUNT(a.id) AS abonnes FROM PLAN_ABONNEMENT p "
            "LEFT JOIN ABONNEMENT a ON a.plan_id = p.id AND a.statut = 'ACTIF' "
            "GROUP BY p.id, p.nom, p.code, p.prix ORDER BY p.prix, p.id",
            [=](const orm::Result &r)
            {
                Json::Value liste(Json::arrayValue);
                for (const auto &l : r)
                {
                    Json::Value e;
                    e["nom"] = l["nom"].as<std::string>();
                    e["code"] = l["code"].as<std::string>();
                    e["abonnes"] = (Json::Int64)l["abonnes"].as<int64_t>();
                    liste.append(e);
                }
                (*corps)["repartition_plans"] = liste;
                etapeEntreprises();
            },
            erreurBd);
    };

    // 1) Compteurs et alertes
    db->execSqlAsync(
        "SELECT "
        " (SELECT COUNT(*) FROM ENTREPRISE e WHERE e.statut = 'ACTIF' AND " +
            SANS_ADMIN_GENERAL + ") AS entreprises_actives, "
                                 " (SELECT COUNT(*) FROM ENTREPRISE e WHERE e.statut <> 'ACTIF' AND " +
            SANS_ADMIN_GENERAL + ") AS entreprises_suspendues, "
                                 " (SELECT COUNT(*) FROM UTILISATEUR WHERE statut = 'ACTIF') AS utilisateurs, "
                                 " (SELECT COUNT(*) FROM UTILISATEUR WHERE created_at >= DATE_SUB(NOW(), INTERVAL 30 DAY)) AS inscriptions_30j, "
                                 " (SELECT COUNT(*) FROM TICKET) AS tickets, "
                                 " (SELECT COUNT(*) FROM TICKET WHERE statut IN ('OUVERT', 'EN_COURS', 'EN_ATTENTE_CLIENT')) AS tickets_ouverts, "
                                 " (SELECT COUNT(*) FROM BIEN_CLIENT) AS biens, "
                                 " (SELECT COALESCE(SUM(montant), 0) FROM PAIEMENT_ABONNEMENT "
                                 "   WHERE statut = 'REUSSI' AND date_paiement >= DATE_SUB(NOW(), INTERVAL 30 DAY)) AS paiements_30j, "
                                 " (SELECT COUNT(*) FROM PAIEMENT_ABONNEMENT "
                                 "   WHERE statut = 'ECHOUE' AND created_at >= DATE_SUB(NOW(), INTERVAL 7 DAY)) AS paiements_echoues_7j, "
                                 " (SELECT COUNT(*) FROM ABONNEMENT a JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id "
                                 "   WHERE a.statut = 'ACTIF' AND p.prix > 0 "
                                 "   AND a.date_fin BETWEEN CURDATE() AND DATE_ADD(CURDATE(), INTERVAL 7 DAY)) AS abonnements_expirant_7j, "
                                 " (SELECT COUNT(*) FROM ENTREPRISE e WHERE e.statut = 'ACTIF' AND " +
            SANS_ADMIN_GENERAL +
            "   AND NOT EXISTS (SELECT 1 FROM ABONNEMENT a WHERE a.entreprise_id = e.id AND a.statut = 'ACTIF')) AS entreprises_sans_abonnement",
        [=](const orm::Result &r)
        {
            const auto &l = r[0];
            auto &ind = (*corps)["indicateurs"];
            for (const char *cle : {"entreprises_actives", "entreprises_suspendues", "utilisateurs", "inscriptions_30j",
                                    "tickets", "tickets_ouverts", "biens", "paiements_echoues_7j",
                                    "abonnements_expirant_7j", "entreprises_sans_abonnement"})
                ind[cle] = (Json::Int64)l[cle].as<int64_t>();
            ind["paiements_30j"] = l["paiements_30j"].as<double>();
            etapePlans();
        },
        erreurBd);
}

// ------------------------------------------------------------
// GET /api/v1/admin/entreprises
// ------------------------------------------------------------
void AdminController::entreprises(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback)
{
    app().getDbClient()->execSqlAsync(
        "SELECT e.id, e.nom, e.ville, e.email, e.statut, e.created_at, p.nom AS plan_nom, a.date_fin AS abonnement_fin, "
        " (SELECT COUNT(*) FROM MEMBRE_ENTREPRISE m WHERE m.entreprise_id = e.id AND m.statut = 'ACTIF') AS membres, "
        " (SELECT COUNT(*) FROM TICKET t WHERE t.entreprise_id = e.id) AS tickets, "
        " (SELECT COUNT(*) FROM ACQUISITION q WHERE q.entreprise_id = e.id) AS ventes, "
        " (SELECT u.nom FROM MEMBRE_ENTREPRISE m JOIN UTILISATEUR u ON u.id = m.utilisateur_id "
        "   WHERE m.entreprise_id = e.id AND m.role = 'ADMIN_ENTREPRISE' LIMIT 1) AS admin_nom, "
        " (SELECT u.email FROM MEMBRE_ENTREPRISE m JOIN UTILISATEUR u ON u.id = m.utilisateur_id "
        "   WHERE m.entreprise_id = e.id AND m.role = 'ADMIN_ENTREPRISE' LIMIT 1) AS admin_email "
        "FROM ENTREPRISE e "
        "LEFT JOIN ABONNEMENT a ON a.entreprise_id = e.id AND a.statut = 'ACTIF' "
        "LEFT JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id "
        "WHERE " +
            SANS_ADMIN_GENERAL + " ORDER BY e.created_at DESC, e.id DESC LIMIT 300",
        [callback](const orm::Result &r)
        {
            Json::Value liste(Json::arrayValue);
            for (const auto &l : r)
            {
                Json::Value e;
                e["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                e["nom"] = l["nom"].as<std::string>();
                e["ville"] = texteOuNull(l, "ville");
                e["email"] = texteOuNull(l, "email");
                e["statut"] = l["statut"].as<std::string>();
                e["created_at"] = l["created_at"].as<std::string>();
                e["plan_nom"] = texteOuNull(l, "plan_nom");
                e["abonnement_fin"] = texteOuNull(l, "abonnement_fin");
                e["membres"] = (Json::Int64)l["membres"].as<int64_t>();
                e["tickets"] = (Json::Int64)l["tickets"].as<int64_t>();
                e["ventes"] = (Json::Int64)l["ventes"].as<int64_t>();
                e["admin_nom"] = texteOuNull(l, "admin_nom");
                e["admin_email"] = texteOuNull(l, "admin_email");
                liste.append(e);
            }
            Json::Value corps;
            corps["entreprises"] = liste;
            callback(HttpResponse::newHttpJsonResponse(corps));
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); });
}

// ------------------------------------------------------------
// POST /api/v1/admin/entreprises/{id}/statut
// Corps : { statut }  (ACTIF ou SUSPENDU)
// ------------------------------------------------------------
void AdminController::statutEntreprise(const HttpRequestPtr &req,
                                       std::function<void(const HttpResponsePtr &)> &&callback,
                                       uint64_t id)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string statut = texte(*json, "statut");
    if (statut != "ACTIF" && statut != "SUSPENDU")
    {
        Json::Value e(Json::objectValue);
        e["statut"] = "Statut invalide.";
        callback(erreurValidation(e));
        return;
    }

    app().getDbClient()->execSqlAsync(
        "SELECT e.nom, e.statut FROM ENTREPRISE e WHERE e.id = ? AND " + SANS_ADMIN_GENERAL,
        [=](const orm::Result &r)
        {
            if (r.empty())
            {
                callback(erreur(k404NotFound, "Entreprise introuvable."));
                return;
            }
            std::string nom = r[0]["nom"].as<std::string>();
            if (r[0]["statut"].as<std::string>() == statut)
            {
                Json::Value corps;
                corps["message"] = "L'entreprise a déjà ce statut.";
                callback(HttpResponse::newHttpJsonResponse(corps));
                return;
            }

            app().getDbClient()->execSqlAsync(
                "UPDATE ENTREPRISE SET statut = ? WHERE id = ?",
                [=](const orm::Result &)
                {
                    Json::Value valeur;
                    valeur["nom"] = nom;
                    valeur["statut"] = statut;
                    audit(req, uid, id, statut == "ACTIF" ? "ENTREPRISE_REACTIVEE" : "ENTREPRISE_SUSPENDUE",
                          "ENTREPRISE", id, valeur);

                    if (statut == "SUSPENDU")
                        notifierAdminsEntreprise(id, "Entreprise suspendue",
                                                 "L'entreprise " + nom + " a été suspendue par l'administration de SAVora.");
                    else
                        notifierAdminsEntreprise(id, "Entreprise réactivée",
                                                 "L'entreprise " + nom + " est de nouveau active.");

                    Json::Value corps;
                    corps["message"] = statut == "ACTIF" ? "Entreprise réactivée." : "Entreprise suspendue.";
                    callback(HttpResponse::newHttpJsonResponse(corps));
                },
                [callback](const orm::DrogonDbException &e)
                { erreurServeur(callback, e); },
                statut, id);
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        id);
}

// ------------------------------------------------------------
// Plans d'abonnement
// ------------------------------------------------------------
struct ChampsPlan
{
    std::string nom, code, description;
    double prix = 0;
    int duree = 1;
    int maxUtilisateurs = 0; // 0 = illimité
    Json::Value fonctionnalites = Json::Value(Json::arrayValue);
};

static Json::Value lirePlan(const Json::Value &json, ChampsPlan &p, bool avecCode)
{
    p.nom = texte(json, "nom");
    p.code = texte(json, "code");
    p.description = texte(json, "description");

    Json::Value erreurs(Json::objectValue);
    if (p.nom.empty())
        erreurs["nom"] = "Le nom est obligatoire.";
    else if (p.nom.size() > 100)
        erreurs["nom"] = "Le nom est trop long.";
    if (avecCode && !std::regex_match(p.code, std::regex("^[A-Z0-9_]{2,50}$")))
        erreurs["code"] = "Code invalide : 2 à 50 caractères (majuscules, chiffres et _).";
    if (p.description.size() > 2000)
        erreurs["description"] = "La description est trop longue.";

    const Json::Value &prix = json["prix"];
    if (!prix.isNumeric() || prix.asDouble() < 0.0 || prix.asDouble() > 999999999.0)
        erreurs["prix"] = "Le prix doit être un nombre positif ou nul.";
    else
        p.prix = prix.asDouble();

    const Json::Value &duree = json["duree_mois"];
    if (!duree.isInt() || duree.asInt() < 1 || duree.asInt() > 24)
        erreurs["duree_mois"] = "La durée doit être comprise entre 1 et 24 mois.";
    else
        p.duree = duree.asInt();

    const Json::Value &max = json["max_utilisateurs"];
    if (max.isInt())
    {
        if (max.asInt() < 0 || max.asInt() > 100000)
            erreurs["max_utilisateurs"] = "Limite invalide (laissez vide pour illimité).";
        else
            p.maxUtilisateurs = max.asInt();
    }
    else if (!max.isNull())
    {
        erreurs["max_utilisateurs"] = "Limite invalide (laissez vide pour illimité).";
    }

    const Json::Value &f = json["fonctionnalites"];
    if (f.isArray())
    {
        if (f.size() > 8)
            erreurs["fonctionnalites"] = "8 fonctionnalités au maximum.";
        else
        {
            for (const auto &x : f)
            {
                if (!x.isString())
                    continue;
                Json::Value tmp;
                tmp["t"] = x;
                std::string t = texte(tmp, "t");
                if (t.empty())
                    continue;
                if (t.size() > 120)
                    erreurs["fonctionnalites"] = "Chaque fonctionnalité fait 120 caractères au maximum.";
                else
                    p.fonctionnalites.append(t);
            }
        }
    }
    return erreurs;
}

// GET /api/v1/admin/plans
void AdminController::plans(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback)
{
    app().getDbClient()->execSqlAsync(
        "SELECT p.id, p.nom, p.code, p.description, p.prix, p.devise, p.duree_mois, p.max_utilisateurs, "
        "       p.fonctionnalites, p.statut, "
        "       (SELECT COUNT(*) FROM ABONNEMENT a WHERE a.plan_id = p.id AND a.statut = 'ACTIF') AS abonnes "
        "FROM PLAN_ABONNEMENT p ORDER BY p.prix, p.id",
        [callback](const orm::Result &r)
        {
            Json::Value liste(Json::arrayValue);
            for (const auto &l : r)
            {
                Json::Value p;
                p["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                p["nom"] = l["nom"].as<std::string>();
                p["code"] = l["code"].as<std::string>();
                p["description"] = texteOuNull(l, "description");
                p["prix"] = l["prix"].as<double>();
                p["devise"] = l["devise"].as<std::string>();
                p["duree_mois"] = l["duree_mois"].as<int>();
                p["max_utilisateurs"] = l["max_utilisateurs"].isNull() ? Json::Value()
                                                                       : Json::Value(l["max_utilisateurs"].as<int>());
                p["fonctionnalites"] = listeDepuisJson(l, "fonctionnalites");
                p["statut"] = l["statut"].as<std::string>();
                p["abonnes"] = (Json::Int64)l["abonnes"].as<int64_t>();
                liste.append(p);
            }
            Json::Value corps;
            corps["plans"] = liste;
            callback(HttpResponse::newHttpJsonResponse(corps));
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); });
}

// POST /api/v1/admin/plans   (création)
void AdminController::creerPlan(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    ChampsPlan p;
    Json::Value erreurs = lirePlan(*json, p, true);
    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    auto erreurBd = [callback](const orm::DrogonDbException &e)
    { erreurServeur(callback, e); };
    app().getDbClient()->execSqlAsync(
        "SELECT id FROM PLAN_ABONNEMENT WHERE code = ?",
        [=](const orm::Result &r)
        {
            if (!r.empty())
            {
                Json::Value e(Json::objectValue);
                e["code"] = "Ce code existe déjà.";
                auto resp = erreurValidation(e);
                resp->setStatusCode(k409Conflict);
                callback(resp);
                return;
            }
            app().getDbClient()->execSqlAsync(
                "INSERT INTO PLAN_ABONNEMENT (nom, code, description, prix, devise, duree_mois, max_utilisateurs, fonctionnalites) "
                "VALUES (?, ?, NULLIF(?, ''), ?, 'XAF', ?, NULLIF(?, 0), ?)",
                [=](const orm::Result &ri)
                {
                    uint64_t planId = ri.insertId();
                    Json::Value valeur;
                    valeur["code"] = p.code;
                    valeur["nom"] = p.nom;
                    valeur["prix"] = p.prix;
                    audit(req, uid, 0, "PLAN_CREE", "PLAN_ABONNEMENT", planId, valeur);

                    Json::Value corps;
                    corps["message"] = "Plan créé.";
                    corps["id"] = (Json::UInt64)planId;
                    auto resp = HttpResponse::newHttpJsonResponse(corps);
                    resp->setStatusCode(k201Created);
                    callback(resp);
                },
                erreurBd,
                p.nom, p.code, p.description, p.prix, p.duree, p.maxUtilisateurs, enJson(p.fonctionnalites));
        },
        erreurBd,
        p.code);
}

// POST /api/v1/admin/plans/{id}   (modification : le code ne change pas)
void AdminController::modifierPlan(const HttpRequestPtr &req,
                                   std::function<void(const HttpResponsePtr &)> &&callback,
                                   uint64_t id)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    ChampsPlan p;
    Json::Value erreurs = lirePlan(*json, p, false);
    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    app().getDbClient()->execSqlAsync(
        "SELECT code FROM PLAN_ABONNEMENT WHERE id = ?",
        [=](const orm::Result &r)
        {
            if (r.empty())
            {
                callback(erreur(k404NotFound, "Plan introuvable."));
                return;
            }
            std::string code = r[0]["code"].as<std::string>();
            if (code == "GRATUIT" && p.prix != 0.0)
            {
                Json::Value e(Json::objectValue);
                e["prix"] = "Le plan gratuit doit rester à 0.";
                callback(erreurValidation(e));
                return;
            }

            app().getDbClient()->execSqlAsync(
                "UPDATE PLAN_ABONNEMENT SET nom = ?, description = NULLIF(?, ''), prix = ?, duree_mois = ?, "
                "max_utilisateurs = NULLIF(?, 0), fonctionnalites = ? WHERE id = ?",
                [=](const orm::Result &)
                {
                    Json::Value valeur;
                    valeur["code"] = code;
                    valeur["nom"] = p.nom;
                    valeur["prix"] = p.prix;
                    audit(req, uid, 0, "PLAN_MODIFIE", "PLAN_ABONNEMENT", id, valeur);

                    Json::Value corps;
                    corps["message"] = "Plan mis à jour. Les abonnements en cours gardent leur montant.";
                    callback(HttpResponse::newHttpJsonResponse(corps));
                },
                [callback](const orm::DrogonDbException &e)
                { erreurServeur(callback, e); },
                p.nom, p.description, p.prix, p.duree, p.maxUtilisateurs, enJson(p.fonctionnalites), id);
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        id);
}

// POST /api/v1/admin/plans/{id}/statut   Corps : { statut } (ACTIF ou INACTIF)
void AdminController::statutPlan(const HttpRequestPtr &req,
                                 std::function<void(const HttpResponsePtr &)> &&callback,
                                 uint64_t id)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string statut = texte(*json, "statut");
    if (statut != "ACTIF" && statut != "INACTIF")
    {
        Json::Value e(Json::objectValue);
        e["statut"] = "Statut invalide.";
        callback(erreurValidation(e));
        return;
    }

    app().getDbClient()->execSqlAsync(
        "SELECT code, statut FROM PLAN_ABONNEMENT WHERE id = ?",
        [=](const orm::Result &r)
        {
            if (r.empty())
            {
                callback(erreur(k404NotFound, "Plan introuvable."));
                return;
            }
            std::string code = r[0]["code"].as<std::string>();
            if (code == "GRATUIT" && statut == "INACTIF")
            {
                callback(erreur(k409Conflict, "Le plan gratuit ne peut pas être désactivé."));
                return;
            }
            if (r[0]["statut"].as<std::string>() == statut)
            {
                Json::Value corps;
                corps["message"] = "Le plan a déjà ce statut.";
                callback(HttpResponse::newHttpJsonResponse(corps));
                return;
            }

            app().getDbClient()->execSqlAsync(
                "UPDATE PLAN_ABONNEMENT SET statut = ? WHERE id = ?",
                [=](const orm::Result &)
                {
                    Json::Value valeur;
                    valeur["code"] = code;
                    valeur["statut"] = statut;
                    audit(req, uid, 0, statut == "ACTIF" ? "PLAN_ACTIVE" : "PLAN_DESACTIVE", "PLAN_ABONNEMENT", id, valeur);

                    Json::Value corps;
                    corps["message"] = statut == "ACTIF" ? "Plan activé." : "Plan désactivé : il n'est plus proposé.";
                    callback(HttpResponse::newHttpJsonResponse(corps));
                },
                [callback](const orm::DrogonDbException &e)
                { erreurServeur(callback, e); },
                statut, id);
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        id);
}

// ------------------------------------------------------------
// GET /api/v1/admin/paiements
// ------------------------------------------------------------
void AdminController::paiements(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback)
{
    app().getDbClient()->execSqlAsync(
        "SELECT pa.id, pa.reference_transaction, pa.montant, pa.devise, pa.mode_paiement, pa.statut, pa.created_at, "
        "       e.nom AS entreprise_nom, p.nom AS plan_nom "
        "FROM PAIEMENT_ABONNEMENT pa "
        "JOIN ABONNEMENT a ON a.id = pa.abonnement_id "
        "JOIN ENTREPRISE e ON e.id = a.entreprise_id "
        "JOIN PLAN_ABONNEMENT p ON p.id = a.plan_id "
        "ORDER BY pa.created_at DESC, pa.id DESC LIMIT 100",
        [callback](const orm::Result &r)
        {
            Json::Value liste(Json::arrayValue);
            for (const auto &l : r)
            {
                Json::Value e;
                e["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                e["reference"] = l["reference_transaction"].as<std::string>();
                e["montant"] = l["montant"].as<double>();
                e["devise"] = l["devise"].as<std::string>();
                e["mode_paiement"] = l["mode_paiement"].as<std::string>();
                e["statut"] = l["statut"].as<std::string>();
                e["created_at"] = l["created_at"].as<std::string>();
                e["entreprise_nom"] = l["entreprise_nom"].as<std::string>();
                e["plan_nom"] = l["plan_nom"].as<std::string>();
                liste.append(e);
            }
            Json::Value corps;
            corps["paiements"] = liste;
            callback(HttpResponse::newHttpJsonResponse(corps));
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); });
}

// ------------------------------------------------------------
// GET /api/v1/admin/utilisateurs
// ------------------------------------------------------------
void AdminController::utilisateurs(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback)
{
    app().getDbClient()->execSqlAsync(
        "SELECT u.id, u.nom, u.email, u.telephone, u.statut, u.photo, u.created_at, "
        " (SELECT COUNT(*) FROM MEMBRE_ENTREPRISE m WHERE m.utilisateur_id = u.id AND m.statut = 'ACTIF' "
        "   AND m.role <> 'ADMIN_GENERAL') AS entreprises, "
        " EXISTS (SELECT 1 FROM MEMBRE_ENTREPRISE m WHERE m.utilisateur_id = u.id AND m.role = 'ADMIN_GENERAL') AS est_admin_general "
        "FROM UTILISATEUR u ORDER BY u.id DESC LIMIT 300",
        [callback](const orm::Result &r)
        {
            Json::Value liste(Json::arrayValue);
            for (const auto &l : r)
            {
                Json::Value e;
                e["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                e["nom"] = l["nom"].as<std::string>();
                e["email"] = l["email"].as<std::string>();
                e["telephone"] = texteOuNull(l, "telephone");
                e["statut"] = l["statut"].as<std::string>();
                e["photo"] = texteOuNull(l, "photo");
                e["created_at"] = l["created_at"].as<std::string>();
                e["entreprises"] = (Json::Int64)l["entreprises"].as<int64_t>();
                e["est_admin_general"] = l["est_admin_general"].as<int>() != 0;
                liste.append(e);
            }
            Json::Value corps;
            corps["utilisateurs"] = liste;
            callback(HttpResponse::newHttpJsonResponse(corps));
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); });
}

// POST /api/v1/admin/utilisateurs/{id}/statut   Corps : { statut } (ACTIF ou INACTIF)
void AdminController::statutUtilisateur(const HttpRequestPtr &req,
                                        std::function<void(const HttpResponsePtr &)> &&callback,
                                        uint64_t id)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string statut = texte(*json, "statut");
    if (statut != "ACTIF" && statut != "INACTIF")
    {
        Json::Value e(Json::objectValue);
        e["statut"] = "Statut invalide.";
        callback(erreurValidation(e));
        return;
    }
    if (id == uid)
    {
        callback(erreur(k409Conflict, "Vous ne pouvez pas désactiver votre propre compte."));
        return;
    }

    app().getDbClient()->execSqlAsync(
        "SELECT u.email, u.statut, "
        " EXISTS (SELECT 1 FROM MEMBRE_ENTREPRISE m WHERE m.utilisateur_id = u.id AND m.role = 'ADMIN_GENERAL') AS est_admin_general "
        "FROM UTILISATEUR u WHERE u.id = ?",
        [=](const orm::Result &r)
        {
            if (r.empty())
            {
                callback(erreur(k404NotFound, "Utilisateur introuvable."));
                return;
            }
            if (r[0]["est_admin_general"].as<int>() != 0)
            {
                callback(erreur(k403Forbidden, "Le compte de l'administrateur général ne peut pas être modifié."));
                return;
            }
            std::string email = r[0]["email"].as<std::string>();
            if (r[0]["statut"].as<std::string>() == statut)
            {
                Json::Value corps;
                corps["message"] = "Le compte a déjà ce statut.";
                callback(HttpResponse::newHttpJsonResponse(corps));
                return;
            }

            app().getDbClient()->execSqlAsync(
                "UPDATE UTILISATEUR SET statut = ? WHERE id = ?",
                [=](const orm::Result &)
                {
                    Json::Value valeur;
                    valeur["email"] = email;
                    valeur["statut"] = statut;
                    audit(req, uid, 0, statut == "ACTIF" ? "UTILISATEUR_REACTIVE" : "UTILISATEUR_DESACTIVE",
                          "UTILISATEUR", id, valeur);

                    if (statut == "ACTIF")
                        notifier(id, "Compte réactivé", "Votre compte SAVora est de nouveau actif.", "SYSTEME");

                    Json::Value corps;
                    corps["message"] = statut == "ACTIF" ? "Compte réactivé." : "Compte désactivé.";
                    callback(HttpResponse::newHttpJsonResponse(corps));
                },
                [callback](const orm::DrogonDbException &e)
                { erreurServeur(callback, e); },
                statut, id);
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        id);
}

// ------------------------------------------------------------
// GET /api/v1/admin/audit?action=...
// ------------------------------------------------------------
void AdminController::journal(const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&callback)
{
    std::string action = req->getParameter("action");
    if (action.size() > 100)
        action = "";

    auto db = app().getDbClient();
    auto erreurBd = [callback](const orm::DrogonDbException &e)
    { erreurServeur(callback, e); };
    auto corps = std::make_shared<Json::Value>();

    db->execSqlAsync(
        "SELECT a.action, a.entite, a.entite_id, a.nouvelle_valeur, a.adresse_ip, a.created_at, "
        "       u.nom AS auteur, e.nom AS entreprise_nom "
        "FROM AUDIT_LOG a "
        "LEFT JOIN UTILISATEUR u ON u.id = a.utilisateur_id "
        "LEFT JOIN ENTREPRISE e ON e.id = a.entreprise_id "
        "WHERE (? = '' OR a.action = ?) ORDER BY a.created_at DESC, a.id DESC LIMIT 100",
        [=](const orm::Result &r)
        {
            Json::Value liste(Json::arrayValue);
            for (const auto &l : r)
            {
                Json::Value e;
                e["action"] = l["action"].as<std::string>();
                e["entite"] = texteOuNull(l, "entite");
                e["entite_id"] = l["entite_id"].isNull() ? Json::Value() : Json::Value((Json::UInt64)l["entite_id"].as<uint64_t>());
                e["details"] = jsonDepuisTexte(l, "nouvelle_valeur");
                e["adresse_ip"] = texteOuNull(l, "adresse_ip");
                e["created_at"] = l["created_at"].as<std::string>();
                e["auteur"] = texteOuNull(l, "auteur");
                e["entreprise_nom"] = texteOuNull(l, "entreprise_nom");
                liste.append(e);
            }
            (*corps)["audit"] = liste;

            // Liste des actions connues, pour le filtre
            db->execSqlAsync(
                "SELECT DISTINCT action FROM AUDIT_LOG ORDER BY action",
                [=](const orm::Result &ra)
                {
                    Json::Value actions(Json::arrayValue);
                    for (const auto &l : ra)
                        actions.append(l["action"].as<std::string>());
                    (*corps)["actions"] = actions;
                    callback(HttpResponse::newHttpJsonResponse(*corps));
                },
                erreurBd);
        },
        erreurBd,
        action, action);
}
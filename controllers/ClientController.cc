#include "ClientController.h"
#include <drogon/drogon.h>

using namespace drogon;

// ------------------------------------------------------------
// Utilitaires
// ------------------------------------------------------------

// Identifiant de l'utilisateur connecté (le filtre garantit qu'il existe)
static uint64_t idUtilisateur(const HttpRequestPtr &req)
{
    return req->session()->get<uint64_t>("user_id");
}

// Réponse 500 en cas d'erreur de base de données
static void erreurServeur(const std::function<void(const HttpResponsePtr &)> &callback,
                          const orm::DrogonDbException &e)
{
    LOG_ERROR << e.base().what();
    Json::Value corps;
    corps["message"] = "Erreur serveur.";
    auto resp = HttpResponse::newHttpJsonResponse(corps);
    resp->setStatusCode(k500InternalServerError);
    callback(resp);
}

// Convertit la garantie d'une ligne SQL en JSON (null si le bien n'a pas de garantie)
static Json::Value garantieEnJson(const orm::Row &ligne)
{
    if (ligne["garantie_id"].isNull())
        return Json::Value(); // null

    int restants = ligne["jours_restants"].as<int>();
    int ecoules = ligne["jours_ecoules"].as<int>();
    int total = ligne["jours_total"].as<int>();

    int progression = total > 0 ? ecoules * 100 / total : 100;
    if (progression < 0)
        progression = 0;
    if (progression > 100)
        progression = 100;

    // etat : expiree / bientot (30 jours ou moins) / active
    std::string etat = "active";
    if (restants < 0)
        etat = "expiree";
    else if (restants <= 30)
        etat = "bientot";

    Json::Value g;
    g["type"] = ligne["garantie_type"].as<std::string>();
    g["date_debut"] = ligne["date_debut"].as<std::string>();
    g["date_fin"] = ligne["date_fin"].as<std::string>();
    g["couverture"] = ligne["couverture"].isNull() ? "" : ligne["couverture"].as<std::string>();
    g["jours_restants"] = restants;
    g["progression"] = progression;
    g["etat"] = etat;
    return g;
}

// Espace demandé : 0 = espace client, sinon identifiant de l'entreprise (paramètre ?entreprise=)
static uint64_t espaceDemande(const HttpRequestPtr &req)
{
    const std::string valeur = req->getParameter("entreprise");
    if (valeur.empty() || valeur.size() > 18 || valeur.find_first_not_of("0123456789") != std::string::npos)
        return 0;
    return std::stoull(valeur);
}

// ------------------------------------------------------------
// GET /api/v1/client/stats
// ------------------------------------------------------------
void ClientController::stats(const HttpRequestPtr &req,
                             std::function<void(const HttpResponsePtr &)> &&callback)
{
    uint64_t uid = idUtilisateur(req);

    app().getDbClient()->execSqlAsync(
        "SELECT "
        " (SELECT COUNT(*) FROM BIEN_CLIENT "
        "   WHERE utilisateur_id = ? AND statut = 'ACTIF') AS biens, "
        " (SELECT COUNT(*) FROM GARANTIE g JOIN BIEN_CLIENT b ON b.id = g.bien_client_id "
        "   WHERE b.utilisateur_id = ? AND g.statut = 'ACTIVE' AND g.date_fin >= CURDATE()) AS garanties_actives, "
        " (SELECT COUNT(*) FROM GARANTIE g JOIN BIEN_CLIENT b ON b.id = g.bien_client_id "
        "   WHERE b.utilisateur_id = ? AND g.statut = 'ACTIVE' "
        "   AND g.date_fin BETWEEN CURDATE() AND DATE_ADD(CURDATE(), INTERVAL 30 DAY)) AS garanties_bientot, "
        " (SELECT COUNT(*) FROM TICKET "
        "   WHERE utilisateur_id = ? AND statut IN ('OUVERT','EN_COURS','EN_ATTENTE_CLIENT')) AS tickets_en_cours",
        [callback](const orm::Result &r)
        {
            Json::Value corps;
            corps["biens"] = (Json::Int64)r[0]["biens"].as<int64_t>();
            corps["garanties_actives"] = (Json::Int64)r[0]["garanties_actives"].as<int64_t>();
            corps["garanties_bientot"] = (Json::Int64)r[0]["garanties_bientot"].as<int64_t>();
            corps["tickets_en_cours"] = (Json::Int64)r[0]["tickets_en_cours"].as<int64_t>();
            callback(HttpResponse::newHttpJsonResponse(corps));
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        uid, uid, uid, uid);
}

// ------------------------------------------------------------
// GET /api/v1/client/biens
// Un bien par ligne, avec sa garantie la plus récente
// ------------------------------------------------------------
void ClientController::biens(const HttpRequestPtr &req,
                             std::function<void(const HttpResponsePtr &)> &&callback)
{
    uint64_t uid = idUtilisateur(req);

    app().getDbClient()->execSqlAsync(
        "SELECT b.id, b.entreprise_id, al.nom_produit, al.reference_produit, "
        "       e.nom AS entreprise_nom, a.date_achat, a.numero_facture, "
        "       g.id AS garantie_id, g.type AS garantie_type, g.date_debut, g.date_fin, g.couverture, "
        "       DATEDIFF(g.date_fin, CURDATE()) AS jours_restants, "
        "       DATEDIFF(CURDATE(), g.date_debut) AS jours_ecoules, "
        "       DATEDIFF(g.date_fin, g.date_debut) AS jours_total "
        "FROM BIEN_CLIENT b "
        "JOIN ACQUISITION_LIGNE al ON al.id = b.acquisition_ligne_id "
        "JOIN ACQUISITION a ON a.id = al.acquisition_id "
        "JOIN ENTREPRISE e ON e.id = b.entreprise_id "
        "LEFT JOIN GARANTIE g ON g.bien_client_id = b.id "
        "  AND g.id = (SELECT g2.id FROM GARANTIE g2 WHERE g2.bien_client_id = b.id "
        "              ORDER BY g2.date_fin DESC LIMIT 1) "
        "WHERE b.utilisateur_id = ? AND b.statut = 'ACTIF' "
        "ORDER BY a.date_achat DESC",
        [callback](const orm::Result &r)
        {
            Json::Value liste(Json::arrayValue);
            for (const auto &ligne : r)
            {
                Json::Value bien;
                bien["id"] = (Json::UInt64)ligne["id"].as<uint64_t>();
                bien["entreprise_id"] = (Json::UInt64)ligne["entreprise_id"].as<uint64_t>();
                bien["nom"] = ligne["nom_produit"].as<std::string>();
                bien["reference"] = ligne["reference_produit"].isNull() ? "" : ligne["reference_produit"].as<std::string>();
                bien["entreprise"] = ligne["entreprise_nom"].as<std::string>();
                bien["date_achat"] = ligne["date_achat"].as<std::string>();
                bien["facture"] = ligne["numero_facture"].isNull() ? "" : ligne["numero_facture"].as<std::string>();
                bien["garantie"] = garantieEnJson(ligne);
                liste.append(bien);
            }
            Json::Value corps;
            corps["biens"] = liste;
            callback(HttpResponse::newHttpJsonResponse(corps));
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        uid);
}

// ------------------------------------------------------------
// GET /api/v1/client/notifications
// ------------------------------------------------------------
void ClientController::notifications(const HttpRequestPtr &req,
                                     std::function<void(const HttpResponsePtr &)> &&callback)
{
    uint64_t uid = idUtilisateur(req);
    uint64_t espace = espaceDemande(req);

    app().getDbClient()->execSqlAsync(
        "SELECT id, titre, message, type, lien, lu, created_at "
        "FROM NOTIFICATION WHERE utilisateur_id = ? AND entreprise_id <=> NULLIF(?, 0) "
        "ORDER BY created_at DESC, id DESC LIMIT 100",
        [callback](const orm::Result &r)
        {
            Json::Value liste(Json::arrayValue);
            for (const auto &ligne : r)
            {
                Json::Value n;
                n["id"] = (Json::UInt64)ligne["id"].as<uint64_t>();
                n["titre"] = ligne["titre"].as<std::string>();
                n["message"] = ligne["message"].as<std::string>();
                n["type"] = ligne["type"].as<std::string>();
                n["lien"] = ligne["lien"].isNull() ? "" : ligne["lien"].as<std::string>();
                n["lue"] = ligne["lu"].as<int>() != 0;
                n["created_at"] = ligne["created_at"].as<std::string>();
                liste.append(n);
            }
            Json::Value corps;
            corps["notifications"] = liste;
            callback(HttpResponse::newHttpJsonResponse(corps));
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        uid, espace);
}

// ------------------------------------------------------------
// POST /api/v1/client/notifications/read-all
// ------------------------------------------------------------
void ClientController::toutMarquerLu(const HttpRequestPtr &req,
                                     std::function<void(const HttpResponsePtr &)> &&callback)
{
    uint64_t uid = idUtilisateur(req);
    uint64_t espace = espaceDemande(req);

    app().getDbClient()->execSqlAsync(
        "UPDATE NOTIFICATION SET lu = TRUE, date_lecture = NOW() "
        "WHERE utilisateur_id = ? AND lu = FALSE AND entreprise_id <=> NULLIF(?, 0)",
        [callback](const orm::Result &)
        {
            Json::Value corps;
            corps["message"] = "Notifications marquées comme lues.";
            callback(HttpResponse::newHttpJsonResponse(corps));
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        uid, espace);
}

// ------------------------------------------------------------
// POST /api/v1/client/notifications/{id}/read
// Marque une notification comme lue (uniquement si elle appartient à l'utilisateur)
// ------------------------------------------------------------
void ClientController::marquerLue(const HttpRequestPtr &req,
                                  std::function<void(const HttpResponsePtr &)> &&callback,
                                  uint64_t id)
{
    uint64_t uid = idUtilisateur(req);

    app().getDbClient()->execSqlAsync(
        "UPDATE NOTIFICATION SET lu = TRUE, date_lecture = NOW() "
        "WHERE id = ? AND utilisateur_id = ? AND lu = FALSE",
        [callback](const orm::Result &)
        {
            Json::Value corps;
            corps["message"] = "Notification marquée comme lue.";
            callback(HttpResponse::newHttpJsonResponse(corps));
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        id, uid);
}
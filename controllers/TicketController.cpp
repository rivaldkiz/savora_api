#include "TicketController.h"
#include "../utils/Outils.h"
#include <algorithm>
#include <cstdio>
#include <vector>

using namespace drogon;
using namespace Outils;

// ------------------------------------------------------------
// Utilitaires propres à ce fichier
// ------------------------------------------------------------

static const std::vector<std::string> CATEGORIES = {"Panne technique",
                                                    "Défaut de fabrication",
                                                    "Problème de fonctionnement",
                                                    "Demande de réparation",
                                                    "Demande de remplacement",
                                                    "Réclamation commerciale",
                                                    "Demande d'information"};

static bool categorieValide(const std::string &categorie)
{
    return std::find(CATEGORIES.begin(), CATEGORIES.end(), categorie) != CATEGORIES.end();
}

// 42 -> "TK-0042"
static std::string referenceTicket(uint64_t id)
{
    char tampon[32];
    std::snprintf(tampon, sizeof(tampon), "TK-%04llu", static_cast<unsigned long long>(id));
    return tampon;
}

// Texte de la colonne, ou null JSON si la valeur est NULL en base
static Json::Value texteOuNull(const orm::Row &ligne, const char *colonne)
{
    if (ligne[colonne].isNull())
        return Json::Value();
    return Json::Value(ligne[colonne].as<std::string>());
}

// ------------------------------------------------------------
// GET /api/v1/client/tickets
// ------------------------------------------------------------
void TicketController::liste(const HttpRequestPtr &req,
                             std::function<void(const HttpResponsePtr &)> &&callback)
{
    uint64_t uid = idUtilisateur(req);

    app().getDbClient()->execSqlAsync(
        "SELECT t.id, t.reference, t.categorie, t.titre, t.statut, t.priorite, t.created_at, "
        "       e.nom AS entreprise_nom, al.nom_produit AS bien_nom, u.nom AS agent_nom, u.photo AS agent_photo, "
        "       (SELECT MIN(i.date_debut) FROM INTERVENTION i "
        "         WHERE i.ticket_id = t.id AND i.statut IN ('PLANIFIEE', 'EN_COURS') "
        "           AND i.date_debut >= NOW()) AS prochaine_intervention "
        "FROM TICKET t "
        "JOIN ENTREPRISE e ON e.id = t.entreprise_id "
        "LEFT JOIN BIEN_CLIENT b ON b.id = t.bien_client_id "
        "LEFT JOIN ACQUISITION_LIGNE al ON al.id = b.acquisition_ligne_id "
        "LEFT JOIN MEMBRE_ENTREPRISE m ON m.id = t.membre_assigne_id "
        "LEFT JOIN UTILISATEUR u ON u.id = m.utilisateur_id "
        "WHERE t.utilisateur_id = ? "
        "ORDER BY t.created_at DESC, t.id DESC LIMIT 200",
        [callback](const orm::Result &r)
        {
            Json::Value liste(Json::arrayValue);
            for (const auto &l : r)
            {
                Json::Value t;
                t["id"] = (Json::UInt64)l["id"].as<uint64_t>();
                t["reference"] = l["reference"].as<std::string>();
                t["categorie"] = l["categorie"].as<std::string>();
                t["titre"] = l["titre"].as<std::string>();
                t["statut"] = l["statut"].as<std::string>();
                t["priorite"] = l["priorite"].as<std::string>();
                t["created_at"] = l["created_at"].as<std::string>();
                t["entreprise_nom"] = l["entreprise_nom"].as<std::string>();
                t["bien_nom"] = texteOuNull(l, "bien_nom");
                t["agent_nom"] = texteOuNull(l, "agent_nom");
                t["agent_photo"] = texteOuNull(l, "agent_photo");
                t["prochaine_intervention"] = texteOuNull(l, "prochaine_intervention");
                liste.append(t);
            }
            Json::Value corps;
            corps["tickets"] = liste;
            callback(HttpResponse::newHttpJsonResponse(corps));
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        uid);
}

// ------------------------------------------------------------
// POST /api/v1/client/tickets
// Corps : { bien_client_id?, entreprise_id?, categorie, titre, description }
// ------------------------------------------------------------
void TicketController::creer(const HttpRequestPtr &req,
                             std::function<void(const HttpResponsePtr &)> &&callback)
{
    auto json = req->getJsonObject();
    if (!json)
    {
        callback(erreur(k400BadRequest, "Corps JSON invalide."));
        return;
    }

    uint64_t uid = idUtilisateur(req);
    std::string categorie = texte(*json, "categorie");
    std::string titre = texte(*json, "titre");
    std::string description = texte(*json, "description");
    uint64_t bienId = entier(*json, "bien_client_id");
    uint64_t entrepriseId = entier(*json, "entreprise_id");

    // 1) Validation des champs
    Json::Value erreurs(Json::objectValue);
    if (!categorieValide(categorie))
        erreurs["categorie"] = "Choisissez une catégorie.";
    if (titre.empty())
        erreurs["titre"] = "Le titre est obligatoire.";
    else if (titre.size() > 180)
        erreurs["titre"] = "Le titre est trop long (180 caractères maximum).";
    if (description.empty())
        erreurs["description"] = "La description est obligatoire.";
    else if (description.size() > 5000)
        erreurs["description"] = "La description est trop longue.";
    if (bienId == 0 && entrepriseId == 0)
        erreurs["entreprise_id"] = "Choisissez une entreprise ou un bien.";

    if (!erreurs.empty())
    {
        callback(erreurValidation(erreurs));
        return;
    }

    // 2) Suite du traitement une fois le bien / l'entreprise vérifiés
    auto apresVerification = [=](const orm::Result &r)
    {
        if (r.empty())
        {
            Json::Value e(Json::objectValue);
            e["entreprise_id"] = "Ce bien ou cette entreprise n'est pas disponible pour votre compte.";
            callback(erreurValidation(e));
            return;
        }

        uint64_t entId = r[0]["entreprise_id"].as<uint64_t>();
        std::string entNom = r[0]["entreprise_nom"].as<std::string>();
        uint64_t bId = r[0]["bien_id"].isNull() ? 0 : r[0]["bien_id"].as<uint64_t>();
        uint64_t gId = r[0]["garantie_id"].isNull() ? 0 : r[0]["garantie_id"].as<uint64_t>();

        // 3) Transaction : ticket + référence + historique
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

            // Référence provisoire unique, remplacée juste après par TK-xxxx
            trans->execSqlAsync(
                "INSERT INTO TICKET (reference, entreprise_id, utilisateur_id, bien_client_id, "
                "garantie_id, categorie, titre, description) "
                "VALUES (?, ?, ?, NULLIF(?, 0), NULLIF(?, 0), ?, ?, ?)",
                [=](const orm::Result &res) {
                    uint64_t ticketId = res.insertId();
                    std::string reference = referenceTicket(ticketId);

                    trans->execSqlAsync(
                        "UPDATE TICKET SET reference = ? WHERE id = ?",
                        [=](const orm::Result &) {
                            trans->execSqlAsync(
                                "INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, "
                                "ancien_statut, nouveau_statut, commentaire) "
                                "VALUES (?, ?, 'CREATION', NULL, 'OUVERT', 'Ticket créé par le client')",
                                [=](const orm::Result &) {
                                    // Ticket créé : audit et notifications
                                    Json::Value valeur;
                                    valeur["reference"] = reference;
                                    valeur["titre"] = titre;
                                    valeur["categorie"] = categorie;
                                    valeur["bien_client_id"] = (Json::UInt64)bId;
                                    audit(req, uid, entId, "TICKET_CREE", "TICKET", ticketId, valeur);

                                    notifier(uid,
                                             "Ticket " + reference + " créé",
                                             "Votre demande « " + titre + " » a été enregistrée chez " + entNom + ".",
                                             "TICKET",
                                             "/mes-tickets/" + std::to_string(ticketId));
                                    notifierEquipe(entId,
                                                    uid,
                                                    "Nouveau ticket " + reference,
                                                    "Un client a ouvert un ticket : " + titre,
                                                    "TICKET",
                                                    "/entreprise/" + std::to_string(entId) + "/tickets/" + std::to_string(ticketId));

                                    Json::Value corps;
                                    corps["message"] = "Ticket créé.";
                                    corps["id"] = (Json::UInt64)ticketId;
                                    corps["reference"] = reference;
                                    auto resp = HttpResponse::newHttpJsonResponse(corps);
                                    resp->setStatusCode(k201Created);
                                    callback(resp);
                                },
                                erreurTx,
                                ticketId, uid);
                        },
                        erreurTx,
                        reference, ticketId);
                },
                erreurTx,
                utils::getUuid(), entId, uid, bId, gId, categorie, titre, description); });
    };

    auto erreurBd = [callback](const orm::DrogonDbException &e)
    { erreurServeur(callback, e); };
    auto db = app().getDbClient();

    if (bienId != 0)
    {
        // Le bien doit appartenir à l'utilisateur ; sa garantie la plus récente est liée au ticket
        db->execSqlAsync(
            "SELECT e.id AS entreprise_id, e.nom AS entreprise_nom, b.id AS bien_id, "
            "       (SELECT g.id FROM GARANTIE g WHERE g.bien_client_id = b.id "
            "         ORDER BY g.date_fin DESC LIMIT 1) AS garantie_id "
            "FROM BIEN_CLIENT b "
            "JOIN ENTREPRISE e ON e.id = b.entreprise_id "
            "WHERE b.id = ? AND b.utilisateur_id = ? AND b.statut = 'ACTIF' AND e.statut = 'ACTIF' "
            "AND (? = 0 OR b.entreprise_id = ?)",
            apresVerification, erreurBd,
            bienId, uid, entrepriseId, entrepriseId);
    }
    else
    {
        // Sans bien : l'entreprise doit être active et le client doit y avoir au moins un bien
        db->execSqlAsync(
            "SELECT e.id AS entreprise_id, e.nom AS entreprise_nom, NULL AS bien_id, NULL AS garantie_id "
            "FROM ENTREPRISE e "
            "WHERE e.id = ? AND e.statut = 'ACTIF' "
            "AND EXISTS (SELECT 1 FROM BIEN_CLIENT b WHERE b.entreprise_id = e.id "
            "            AND b.utilisateur_id = ? AND b.statut = 'ACTIF')",
            apresVerification, erreurBd,
            entrepriseId, uid);
    }
}

// ------------------------------------------------------------
// GET /api/v1/client/tickets/{id}
// Ticket + historique + commentaires publics + interventions
// ------------------------------------------------------------
void TicketController::detail(const HttpRequestPtr &req,
                              std::function<void(const HttpResponsePtr &)> &&callback,
                              uint64_t id)
{
    uint64_t uid = idUtilisateur(req);
    auto db = app().getDbClient();
    auto erreurBd = [callback](const orm::DrogonDbException &e)
    { erreurServeur(callback, e); };
    auto corps = std::make_shared<Json::Value>();

    // 1) Le ticket (doit appartenir à l'utilisateur)
    db->execSqlAsync(
        "SELECT t.id, t.reference, t.categorie, t.titre, t.description, t.statut, t.priorite, "
        "       t.created_at, t.date_resolution, t.date_cloture, "
        "       e.nom AS entreprise_nom, al.nom_produit AS bien_nom, "
        "       g.type AS garantie_type, g.date_fin AS garantie_fin, u.nom AS agent_nom "
        "FROM TICKET t "
        "JOIN ENTREPRISE e ON e.id = t.entreprise_id "
        "LEFT JOIN BIEN_CLIENT b ON b.id = t.bien_client_id "
        "LEFT JOIN ACQUISITION_LIGNE al ON al.id = b.acquisition_ligne_id "
        "LEFT JOIN GARANTIE g ON g.id = t.garantie_id "
        "LEFT JOIN MEMBRE_ENTREPRISE m ON m.id = t.membre_assigne_id "
        "LEFT JOIN UTILISATEUR u ON u.id = m.utilisateur_id "
        "WHERE t.id = ? AND t.utilisateur_id = ?",
        [=](const orm::Result &r)
        {
            if (r.empty())
            {
                callback(erreur(k404NotFound, "Ticket introuvable."));
                return;
            }

            const auto &l = r[0];
            Json::Value t;
            t["id"] = (Json::UInt64)l["id"].as<uint64_t>();
            t["reference"] = l["reference"].as<std::string>();
            t["categorie"] = l["categorie"].as<std::string>();
            t["titre"] = l["titre"].as<std::string>();
            t["description"] = l["description"].as<std::string>();
            t["statut"] = l["statut"].as<std::string>();
            t["priorite"] = l["priorite"].as<std::string>();
            t["created_at"] = l["created_at"].as<std::string>();
            t["date_resolution"] = texteOuNull(l, "date_resolution");
            t["date_cloture"] = texteOuNull(l, "date_cloture");
            t["entreprise_nom"] = l["entreprise_nom"].as<std::string>();
            t["bien_nom"] = texteOuNull(l, "bien_nom");
            t["garantie_type"] = texteOuNull(l, "garantie_type");
            t["garantie_fin"] = texteOuNull(l, "garantie_fin");
            t["agent_nom"] = texteOuNull(l, "agent_nom");
            (*corps)["ticket"] = t;

            // 2) Historique (le texte interne des commentaires n'est pas envoyé au client)
            db->execSqlAsync(
                "SELECT h.action, h.ancien_statut, h.nouveau_statut, h.created_at, u.nom "
                "FROM HISTORIQUE_TICKET h JOIN UTILISATEUR u ON u.id = h.utilisateur_id "
                "WHERE h.ticket_id = ? AND h.action <> 'NOTE_INTERNE' ORDER BY h.created_at, h.id",
                [=](const orm::Result &rh)
                {
                    Json::Value histo(Json::arrayValue);
                    for (const auto &h : rh)
                    {
                        Json::Value e;
                        e["action"] = h["action"].as<std::string>();
                        e["ancien_statut"] = texteOuNull(h, "ancien_statut");
                        e["nouveau_statut"] = texteOuNull(h, "nouveau_statut");
                        e["created_at"] = h["created_at"].as<std::string>();
                        e["auteur"] = h["nom"].as<std::string>();
                        histo.append(e);
                    }
                    (*corps)["historique"] = histo;

                    // 3) Commentaires visibles par le client
                    db->execSqlAsync(
                        "SELECT c.id, c.contenu, c.created_at, u.nom, (c.utilisateur_id = ?) AS est_moi "
                        "FROM TICKET_COMMENTAIRE c JOIN UTILISATEUR u ON u.id = c.utilisateur_id "
                        "WHERE c.ticket_id = ? AND c.visibilite = 'PUBLIQUE' "
                        "ORDER BY c.created_at, c.id",
                        [=](const orm::Result &rc)
                        {
                            Json::Value commentaires(Json::arrayValue);
                            for (const auto &c : rc)
                            {
                                Json::Value e;
                                e["id"] = (Json::UInt64)c["id"].as<uint64_t>();
                                e["contenu"] = c["contenu"].as<std::string>();
                                e["created_at"] = c["created_at"].as<std::string>();
                                e["auteur"] = c["nom"].as<std::string>();
                                e["est_moi"] = c["est_moi"].as<int>() != 0;
                                commentaires.append(e);
                            }
                            (*corps)["commentaires"] = commentaires;

                            // 4) Interventions
                            db->execSqlAsync(
                                "SELECT i.id, i.type, i.statut, i.date_debut, i.date_fin, i.resultat, "
                                "       u.nom AS technicien_nom "
                                "FROM INTERVENTION i "
                                "JOIN MEMBRE_ENTREPRISE m ON m.id = i.technicien_id "
                                "JOIN UTILISATEUR u ON u.id = m.utilisateur_id "
                                "WHERE i.ticket_id = ? ORDER BY i.created_at, i.id",
                                [=](const orm::Result &ri)
                                {
                                    Json::Value interventions(Json::arrayValue);
                                    for (const auto &i : ri)
                                    {
                                        Json::Value e;
                                        e["id"] = (Json::UInt64)i["id"].as<uint64_t>();
                                        e["type"] = i["type"].as<std::string>();
                                        e["statut"] = i["statut"].as<std::string>();
                                        e["date_debut"] = texteOuNull(i, "date_debut");
                                        e["date_fin"] = texteOuNull(i, "date_fin");
                                        e["resultat"] = texteOuNull(i, "resultat");
                                        e["technicien"] = i["technicien_nom"].as<std::string>();
                                        interventions.append(e);
                                    }
                                    (*corps)["interventions"] = interventions;
                                    callback(HttpResponse::newHttpJsonResponse(*corps));
                                },
                                erreurBd,
                                id);
                        },
                        erreurBd,
                        uid, id);
                },
                erreurBd,
                id);
        },
        erreurBd,
        id, uid);
}

// ------------------------------------------------------------
// POST /api/v1/client/tickets/{id}/commentaires
// Corps : { contenu }
// ------------------------------------------------------------
void TicketController::commenter(const HttpRequestPtr &req,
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
    std::string contenu = texte(*json, "contenu");

    if (contenu.empty() || contenu.size() > 2000)
    {
        Json::Value e(Json::objectValue);
        e["contenu"] = contenu.empty() ? "Le commentaire est vide." : "Le commentaire est trop long.";
        callback(erreurValidation(e));
        return;
    }

    auto erreurBd = [callback](const orm::DrogonDbException &e)
    { erreurServeur(callback, e); };

    // Le ticket doit appartenir à l'utilisateur et ne pas être clôturé
    app().getDbClient()->execSqlAsync(
        "SELECT entreprise_id, statut, reference FROM TICKET WHERE id = ? AND utilisateur_id = ?",
        [=](const orm::Result &r)
        {
            if (r.empty())
            {
                callback(erreur(k404NotFound, "Ticket introuvable."));
                return;
            }
            if (r[0]["statut"].as<std::string>() == "CLOTURE")
            {
                callback(erreur(k409Conflict, "Ce ticket est clôturé : vous ne pouvez plus le commenter."));
                return;
            }

            uint64_t entId = r[0]["entreprise_id"].as<uint64_t>();
            std::string reference = r[0]["reference"].as<std::string>();

            // Transaction : commentaire + historique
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
                    "INSERT INTO TICKET_COMMENTAIRE (ticket_id, utilisateur_id, contenu, visibilite) "
                    "VALUES (?, ?, ?, 'PUBLIQUE')",
                    [=](const orm::Result &res) {
                        uint64_t commentaireId = res.insertId();

                        trans->execSqlAsync(
                            "INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, "
                            "ancien_statut, nouveau_statut, commentaire) "
                            "VALUES (?, ?, 'COMMENTAIRE', NULL, NULL, 'Commentaire du client')",
                            [=](const orm::Result &) {
                                Json::Value valeur;
                                valeur["reference"] = reference;
                                valeur["commentaire_id"] = (Json::UInt64)commentaireId;
                                audit(req, uid, entId, "TICKET_COMMENTE", "TICKET", id, valeur);

                                notifierAutourDuTicket(entId,
                                                        id,
                                                        uid,
                                                        "Nouveau message sur " + reference,
                                                        "Le client a ajouté un message au ticket.",
                                                        "TICKET",
                                                        "/entreprise/" + std::to_string(entId) + "/tickets/" + std::to_string(id));

                                Json::Value corps;
                                corps["message"] = "Commentaire ajouté.";
                                corps["id"] = (Json::UInt64)commentaireId;
                                auto resp = HttpResponse::newHttpJsonResponse(corps);
                                resp->setStatusCode(k201Created);
                                callback(resp);
                            },
                            erreurTx,
                            id, uid);
                    },
                    erreurTx,
                    id, uid, contenu); });
        },
        erreurBd,
        id, uid);
}

// ------------------------------------------------------------
// POST /api/v1/client/tickets/{id}/confirmer
// Le client confirme la résolution : RESOLU -> CLOTURE
// ------------------------------------------------------------
void TicketController::confirmer(const HttpRequestPtr &req,
                                 std::function<void(const HttpResponsePtr &)> &&callback,
                                 uint64_t id)
{
    uint64_t uid = idUtilisateur(req);
    auto erreurBd = [callback](const orm::DrogonDbException &e)
    { erreurServeur(callback, e); };

    app().getDbClient()->execSqlAsync(
        "SELECT entreprise_id, statut, reference FROM TICKET WHERE id = ? AND utilisateur_id = ?",
        [=](const orm::Result &r)
        {
            if (r.empty())
            {
                callback(erreur(k404NotFound, "Ticket introuvable."));
                return;
            }
            if (r[0]["statut"].as<std::string>() != "RESOLU")
            {
                callback(erreur(k409Conflict, "Seul un ticket résolu peut être confirmé."));
                return;
            }

            uint64_t entId = r[0]["entreprise_id"].as<uint64_t>();
            std::string reference = r[0]["reference"].as<std::string>();

            // Transaction : changement de statut + historique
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

                // Le "AND statut = 'RESOLU'" évite une double confirmation simultanée
                trans->execSqlAsync(
                    "UPDATE TICKET SET statut = 'CLOTURE', date_cloture = NOW() "
                    "WHERE id = ? AND statut = 'RESOLU'",
                    [=](const orm::Result &res) {
                        if (res.affectedRows() == 0)
                        {
                            trans->rollback();
                            callback(erreur(k409Conflict, "Ce ticket n'est plus à confirmer."));
                            return;
                        }

                        trans->execSqlAsync(
                            "INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, "
                            "ancien_statut, nouveau_statut, commentaire) "
                            "VALUES (?, ?, 'CONFIRMATION_CLIENT', 'RESOLU', 'CLOTURE', "
                            "'Résolution confirmée par le client')",
                            [=](const orm::Result &) {
                                Json::Value valeur;
                                valeur["reference"] = reference;
                                valeur["ancien_statut"] = "RESOLU";
                                valeur["nouveau_statut"] = "CLOTURE";
                                audit(req, uid, entId, "TICKET_CLOTURE", "TICKET", id, valeur);

                                notifierAutourDuTicket(entId,
                                                        id,
                                                        uid,
                                                        "Ticket " + reference + " clôturé",
                                                        "Le client a confirmé la résolution.",
                                                        "TICKET_RESOLU",
                                                        "/entreprise/" + std::to_string(entId) + "/tickets/" + std::to_string(id));
                                notifier(uid,
                                         "Ticket " + reference + " clôturé",
                                         "Merci, votre réclamation est clôturée.",
                                         "TICKET_RESOLU",
                                         "/mes-tickets/" + std::to_string(id));

                                Json::Value corps;
                                corps["message"] = "Résolution confirmée.";
                                callback(HttpResponse::newHttpJsonResponse(corps));
                            },
                            erreurTx,
                            id, uid);
                    },
                    erreurTx,
                    id); });
        },
        erreurBd,
        id, uid);
}

// ------------------------------------------------------------
// POST /api/v1/client/tickets/{id}/refuser
// Corps : { motif }
// Le client indique que le problème n'est pas résolu : le ticket est rouvert.
// ------------------------------------------------------------
void TicketController::refuser(const HttpRequestPtr &req,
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
    std::string motif = texte(*json, "motif");
    if (motif.empty() || motif.size() > 2000)
    {
        Json::Value e(Json::objectValue);
        e["motif"] = motif.empty() ? "Expliquez en quelques mots ce qui n'est pas réglé." : "Le message est trop long.";
        callback(erreurValidation(e));
        return;
    }

    app().getDbClient()->execSqlAsync(
        "SELECT entreprise_id, statut, reference FROM TICKET WHERE id = ? AND utilisateur_id = ?",
        [=](const orm::Result &r)
        {
            if (r.empty())
            {
                callback(erreur(k404NotFound, "Ticket introuvable."));
                return;
            }
            if (r[0]["statut"].as<std::string>() != "RESOLU")
            {
                callback(erreur(k409Conflict, "Ce ticket n'est pas en attente de confirmation."));
                return;
            }

            uint64_t entId = r[0]["entreprise_id"].as<uint64_t>();
            std::string reference = r[0]["reference"].as<std::string>();

            // Transaction : ticket rouvert + message du client + historique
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
                    "UPDATE TICKET SET statut = 'EN_COURS', date_resolution = NULL "
                    "WHERE id = ? AND utilisateur_id = ? AND statut = 'RESOLU'",
                    [=](const orm::Result &res) {
                        if (res.affectedRows() == 0)
                        {
                            trans->rollback();
                            callback(erreur(k409Conflict, "Le ticket a changé entre-temps : rechargez la page."));
                            return;
                        }

                        trans->execSqlAsync(
                            "INSERT INTO TICKET_COMMENTAIRE (ticket_id, utilisateur_id, contenu, visibilite) "
                            "VALUES (?, ?, ?, 'PUBLIQUE')",
                            [=](const orm::Result &rc) {
                                uint64_t commentaireId = rc.insertId();

                                trans->execSqlAsync(
                                    "INSERT INTO HISTORIQUE_TICKET (ticket_id, utilisateur_id, action, "
                                    "ancien_statut, nouveau_statut, commentaire) "
                                    "VALUES (?, ?, 'RESOLUTION_REFUSEE', 'RESOLU', 'EN_COURS', "
                                    "'Résolution refusée par le client')",
                                    [=](const orm::Result &) {
                                        Json::Value valeur;
                                        valeur["reference"] = reference;
                                        valeur["commentaire_id"] = (Json::UInt64)commentaireId;
                                        valeur["ancien_statut"] = "RESOLU";
                                        valeur["nouveau_statut"] = "EN_COURS";
                                        audit(req, uid, entId, "TICKET_RESOLUTION_REFUSEE", "TICKET", id, valeur);

                                        notifierAutourDuTicket(
                                            entId, id, uid,
                                            "Résolution refusée sur " + reference,
                                            "Le client indique que le problème n'est pas réglé : le ticket est rouvert.",
                                            "TICKET",
                                            "/entreprise/" + std::to_string(entId) + "/tickets/" + std::to_string(id));

                                        Json::Value corps;
                                        corps["message"] = "Le ticket est rouvert : l'entreprise a été prévenue.";
                                        callback(HttpResponse::newHttpJsonResponse(corps));
                                    },
                                    erreurTx,
                                    id, uid);
                            },
                            erreurTx,
                            id, uid, motif);
                    },
                    erreurTx,
                    id, uid); });
        },
        [callback](const orm::DrogonDbException &e)
        { erreurServeur(callback, e); },
        id, uid);
}